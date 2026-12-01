#
# Copyright (c) 2026 Golioth, Inc.
#
# SPDX-License-Identifier: Apache-2.0
#

import logging
import re
import subprocess
import time
from pathlib import Path

import pytest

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
_SMPMGR_ATTEMPTS = 3


def _read_kconfig_value(config_path: Path, key: str) -> str | None:
    """Read a string Kconfig value from a Zephyr build's ``.config``."""
    if not config_path.exists():
        return None
    pattern = re.compile(rf'^{re.escape(key)}="([^"]*)"$', re.MULTILINE)
    match = pattern.search(config_path.read_text())
    return match.group(1) if match else None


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


def _smpmgr(serial_port, *args):
    """Run smpmgr on the console port, retrying failed attempts."""
    for attempt in range(1, _SMPMGR_ATTEMPTS + 1):
        result = subprocess.run(["smpmgr", "--port", serial_port, *args], check=False)
        if result.returncode == 0:
            return
        if attempt == _SMPMGR_ATTEMPTS:
            result.check_returncode()
        logger.warning("smpmgr failed (attempt %d of %d)", attempt, _SMPMGR_ATTEMPTS)
        time.sleep(1)


def _upload_credentials(serial_port, creds_dir):
    logger.info("Uploading Pouch/HTTP credentials via smpmgr")
    for local_name, remote_path in [
        ("crt.der", "/lfs1/credentials/crt.der"),
        ("key.der", "/lfs1/credentials/key.der"),
    ]:
        _smpmgr(
            serial_port,
            "--mtu",
            "128",
            "file",
            "upload",
            str(creds_dir / local_name),
            remote_path,
        )

        logger.info("Uploaded %s -> %s", local_name, remote_path)


def _provision_hardware(device_object, creds_dir):
    """Upload the credentials to the launched device and reboot it."""
    serial_port = device_object.device_config.serial_configs[0].port

    logger.info("Waiting for the application to start")
    device_object.readlines_until(regex=_CREDENTIALS_CHECK_PATTERN, timeout=60.0)

    # smpmgr needs the console port to itself. Closing the port can end
    # twister's reader thread, so a new reader starts with the connection.
    device_object.disconnect()
    device_object.stop_reader()
    device_object.clear_buffer()

    _upload_credentials(serial_port, creds_dir)
    logger.info("Resetting device")
    _smpmgr(serial_port, "os", "reset")

    device_object.start_reader()
    device_object.connect()


@pytest.fixture(scope="module")
def dut(request, device_object, creds_dir, creds):
    device_object.initialize_log_files(request.node.name)

    is_hardware = device_object.device_config.platform not in _SIMULATOR_PLATFORMS
    if is_hardware and not device_object.device_config.serial_configs[0].port:
        pytest.fail("Credential upload needs a serial port for the device console")

    device_object.launch()

    if is_hardware:
        _provision_hardware(device_object, creds_dir)

    logger.info("Waiting for device to boot and load credentials")
    device_object.readlines_until(regex="Credentials loaded", timeout=60.0)

    yield device_object

    device_object.close()
