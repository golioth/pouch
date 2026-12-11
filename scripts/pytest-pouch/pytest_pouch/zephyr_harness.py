#
# Copyright (c) 2026 Golioth, Inc.
#
# SPDX-License-Identifier: Apache-2.0
#

import logging
import os
import re
import time
from pathlib import Path

import pytest

from . import smp
from .esp_idf_harness import WifiCreds

logger = logging.getLogger(__name__)

_SIMULATOR_PLATFORMS = {
    "native_sim",
    "native_sim/native",
    "native_sim/native/64",
    "nrf52_bsim/native",
}

_CREDENTIALS_CHECK_PATTERN = (
    "Credentials loaded|Failed to load (certificate|private key)"
)

# Output of the shell's ``retval`` command: the value alone on a line,
# possibly after the prompt, which may carry colour codes.
_RETVAL_PATTERN = r"(?:^|\$ )(?:\x1b\[[0-9;]*m)*(-?\d+)\s*$"
_SHELL_COMMAND_TIMEOUT_S = 15.0
_ECHO_HANDSHAKE_TIMEOUT_S = 30.0
_ECHO_ATTEMPT_TIMEOUT_S = 2.0
_WIFI_UNSAFE_CHARS = '"\\'


def _read_kconfig_value(config_path: Path, key: str) -> str | None:
    """Read a Kconfig value from a Zephyr build's ``.config``.

    String values are returned without their quotes.
    """
    if not config_path.exists():
        return None
    pattern = re.compile(rf'^{re.escape(key)}=(?:"([^"]*)"|(\S+))$', re.MULTILINE)
    match = pattern.search(config_path.read_text())
    if not match:
        return None
    return match.group(1) if match.group(1) is not None else match.group(2)


def _twister_out_dir(device_object) -> Path:
    """Find the Twister output directory containing this test build."""
    build_dir = Path(device_object.device_config.build_dir)
    for candidate in (build_dir, *build_dir.parents):
        if (candidate / "testplan.json").is_file():
            return candidate
    pytest.fail(f"Could not locate Twister output directory above {build_dir}")


def _fw_update_bins_root(device_object) -> Path:
    """Compute the fw_update_bins extraction root for the current test's build."""
    return _twister_out_dir(device_object) / "fw_update_bins"


@pytest.fixture(scope="module")
def fw_update_bin(request, device_object) -> Path | None:
    """Resolve OTA update binary path from the twister build context.

    Overrides the default in ``ota_harness``. CLI override
    (``--fw-update-bin``) takes precedence when provided.
    """
    bin_cli = request.config.getoption("--fw-update-bin")
    if bin_cli:
        return Path(bin_cli)
    twister_root = _twister_out_dir(device_object)
    original_bin = (
        device_object.device_config.app_build_dir / "zephyr" / "zephyr.signed.bin"
    )
    return _fw_update_bins_root(device_object) / original_bin.relative_to(twister_root)


@pytest.fixture(scope="module")
def fw_update_version(request, device_object) -> str | None:
    """Resolve OTA update version from the twister build context.

    Overrides the default in ``ota_harness``. CLI override
    (``--fw-update-ver``) takes precedence when provided.
    """
    ver_cli = request.config.getoption("--fw-update-ver")
    if ver_cli:
        return ver_cli
    version_path = _fw_update_bins_root(device_object) / "update-ver-num.txt"
    if version_path.exists():
        return version_path.read_text().strip()
    return None


@pytest.fixture(scope="module")
def fw_update_package(request, device_object) -> str | None:
    """Resolve OTA package name from the twister build's ``.config``.

    Overrides the default in ``ota_harness``. CLI override
    (``--fw-update-pkg-name``) takes precedence when provided.
    """
    pkg_cli = request.config.getoption("--fw-update-pkg-name")
    if pkg_cli:
        return pkg_cli
    config_path = device_object.device_config.app_build_dir / "zephyr" / ".config"
    return _read_kconfig_value(config_path, "CONFIG_EXAMPLE_FW_UPDATE_COMPONENT")


class _Masked(str):
    """A string that tracebacks show as ``'***'`` instead of its value."""

    def __repr__(self) -> str:
        return "'***'"


def _wifi_credentials(request) -> WifiCreds:
    """Resolve the Wi-Fi SSID and PSK from the options or the environment.

    Values are never included in error messages.
    """
    values = {
        name: _Masked(request.config.getoption(option) or os.getenv(variable) or "")
        for name, option, variable in (
            ("WIFI_SSID/--wifi-ssid", "--wifi-ssid", "WIFI_SSID"),
            ("WIFI_PSK/--wifi-psk", "--wifi-psk", "WIFI_PSK"),
        )
    }

    missing = [name for name, value in values.items() if not value]
    if missing:
        pytest.fail(f"Missing Wi-Fi provisioning inputs: {', '.join(missing)}")

    for name, value in values.items():
        if not all(
            char.isascii() and char.isprintable() and char not in _WIFI_UNSAFE_CHARS
            for char in value
        ):
            pytest.fail(
                f"{name} must be printable ASCII without double quotes or "
                "backslashes, which the device shell cannot take"
            )

    ssid, psk = values.values()
    return WifiCreds(ssid, psk)


def _disable_shell_echo(device_object) -> None:
    """Turn the device shell's echo off and wait until it says so.

    Bytes sent while the application is still booting are lost, so the
    handshake is repeated until the shell answers. It carries no secret.
    """
    deadline = time.monotonic() + _ECHO_HANDSHAKE_TIMEOUT_S
    while True:
        device_object.write(b"shell echo off\n")
        device_object.write(b"shell echo\n")
        try:
            device_object.readlines_until(
                regex="Echo status: off", timeout=_ECHO_ATTEMPT_TIMEOUT_S
            )
            return
        except AssertionError:
            if time.monotonic() >= deadline:
                pytest.fail(
                    "The device shell did not confirm 'shell echo off' within "
                    f"{_ECHO_HANDSHAKE_TIMEOUT_S:.0f} s"
                )


def _store_wifi_credentials(device_object, wifi_creds: WifiCreds) -> None:
    """Store the Wi-Fi credentials through the device's shell.

    The shell echoes what it receives and twister logs all console output,
    so echo is off while the PSK is sent. Nothing here logs the command. A
    failed write is reported without its cause, whose frames hold the command.
    """
    device_object.clear_buffer()

    command = _Masked(
        f'wifi cred add -k 1 -s "{wifi_creds.ssid}" -p "{wifi_creds.psk}"'
    )
    try:
        _disable_shell_echo(device_object)

        try:
            device_object.write(f"{command}\n".encode())
        except Exception as error:  # noqa: BLE001
            raise RuntimeError(
                f"Writing to the device console failed: {type(error).__name__}"
            ) from None
        device_object.write(b"retval\n")
        lines = device_object.readlines_until(
            regex=_RETVAL_PATTERN, timeout=_SHELL_COMMAND_TIMEOUT_S
        )
    finally:
        device_object.write(b"shell echo on\n")

    retval = int(re.search(_RETVAL_PATTERN, lines[-1]).group(1))
    if retval != 0:
        pytest.fail(
            f"'wifi cred add' failed with {retval}; shell said: "
            + " | ".join(lines[:-1])
        )
    logger.info("Stored Wi-Fi credentials")


def _provision_hardware(device_object, creds_dir, wifi_creds=None):
    """Upload the credentials to the launched device and reboot it.

    ``wifi_creds`` is optional and stored first. The console port must
    survive the device's reset.
    """
    serial_port = device_object.device_config.serial_configs[0].port

    logger.info("Waiting for the application to start")
    device_object.readlines_until(regex=_CREDENTIALS_CHECK_PATTERN, timeout=60.0)

    if wifi_creds:
        _store_wifi_credentials(device_object, wifi_creds)

    # smpmgr needs the console port to itself. Closing the port can end
    # twister's reader thread, and close() runs twister's post-script only
    # while a reader runs.
    device_object.disconnect()
    device_object.stop_reader()
    device_object.start_reader()
    device_object.clear_buffer()

    smp.upload_credentials(serial_port, creds_dir)
    smp.reset(serial_port)

    device_object.connect()


@pytest.fixture(scope="module")
def dut(request, device_object, creds_dir, creds):
    device_object.initialize_log_files(request.node.name)

    is_hardware = device_object.device_config.platform not in _SIMULATOR_PLATFORMS
    if is_hardware and not device_object.device_config.serial_configs[0].port:
        pytest.fail("Credential upload needs a serial port for the device console")

    wifi_creds = None
    if is_hardware:
        config_path = device_object.device_config.app_build_dir / "zephyr" / ".config"
        if _read_kconfig_value(config_path, "CONFIG_WIFI") == "y":
            wifi_creds = _wifi_credentials(request)

    device_object.launch()

    if is_hardware:
        _provision_hardware(device_object, creds_dir, wifi_creds)

    logger.info("Waiting for device to boot and load credentials")
    device_object.readlines_until(regex="Credentials loaded", timeout=60.0)

    yield device_object

    device_object.close()
