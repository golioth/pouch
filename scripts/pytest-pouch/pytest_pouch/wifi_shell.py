#
# Copyright (c) 2026 Golioth, Inc.
#
# SPDX-License-Identifier: Apache-2.0
#

"""Store Wi-Fi credentials through a device's shell.

``console`` is any object with ``write(bytes)``, ``clear_buffer()`` and
``readlines_until(regex=..., timeout=...)``, which returns the lines read up
to the match as ``list[str]`` and raises ``AssertionError`` on timeout, like
twister's ``DeviceAdapter``.
"""

import errno
import logging
import os
import re
import time

import pytest

from .esp_idf_harness import WifiCreds

logger = logging.getLogger(__name__)

# Output of the shell's ``retval`` command: the value alone on a line,
# possibly after the prompt, which may carry colour codes.
_RETVAL_PATTERN = r"(?:^|\$ )(?:\x1b\[[0-9;]*m)*(-?\d+)\s*$"
# A command without a handler of its own, like ``wifi``, prints its
# subcommands and returns 1 (CONFIG_SHELL_HELP); an unknown one prints
# "<cmd>: command not found" and returns -ENOEXEC.
_SHELL_HELP_PRINTED = 1
_SHELL_COMMAND_NOT_FOUND = -errno.ENOEXEC
_SHELL_COMMAND_TIMEOUT_S = 15.0
_ECHO_HANDSHAKE_TIMEOUT_S = 30.0
_ECHO_ATTEMPT_TIMEOUT_S = 2.0
_WIFI_UNSAFE_CHARS = '"\\'


class _Masked(str):
    """A string that tracebacks show as ``'***'`` instead of its value."""

    def __repr__(self) -> str:
        return "'***'"


def wifi_credentials(request) -> WifiCreds:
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


def _disable_shell_echo(console) -> None:
    """Turn the device shell's echo off and wait until it says so.

    Bytes sent while the application is still booting are lost, so the
    handshake is repeated until the shell answers. It carries no secret.
    """
    deadline = time.monotonic() + _ECHO_HANDSHAKE_TIMEOUT_S
    while True:
        console.write(b"shell echo off\n")
        console.write(b"shell echo\n")
        try:
            console.readlines_until(
                regex="Echo status: off", timeout=_ECHO_ATTEMPT_TIMEOUT_S
            )
            return
        except AssertionError:
            if time.monotonic() >= deadline:
                pytest.fail(
                    "The device shell did not confirm 'shell echo off' within "
                    f"{_ECHO_HANDSHAKE_TIMEOUT_S:.0f} s"
                )


def _run_shell_command(console, command: str) -> tuple[int, list[str]]:
    """Run ``command`` with the shell's echo off.

    Returns the command's ``retval`` and the lines printed before it. A
    failed write of ``command`` is reported without its cause, whose frames
    hold the command.
    """
    console.clear_buffer()

    try:
        _disable_shell_echo(console)

        try:
            console.write(f"{command}\n".encode())
        except Exception as error:  # noqa: BLE001
            raise RuntimeError(
                f"Writing to the device console failed: {type(error).__name__}"
            ) from None
        console.write(b"retval\n")
        lines = console.readlines_until(
            regex=_RETVAL_PATTERN, timeout=_SHELL_COMMAND_TIMEOUT_S
        )
    finally:
        console.write(b"shell echo on\n")

    return int(re.search(_RETVAL_PATTERN, lines[-1]).group(1)), lines[:-1]


def has_wifi_command(console) -> bool:
    """Tell whether the device's shell has a ``wifi`` command.

    Fails the test when the shell's answer is neither of the two expected.
    """
    retval, lines = _run_shell_command(console, "wifi")
    if retval == _SHELL_HELP_PRINTED:
        return True
    if retval == _SHELL_COMMAND_NOT_FOUND and any(
        "wifi: command not found" in line for line in lines
    ):
        return False
    pytest.fail(
        f"Unexpected answer to 'wifi' (retval {retval}); shell said: "
        + " | ".join(lines)
    )


def store_wifi_credentials(console, wifi_creds: WifiCreds) -> None:
    """Store the Wi-Fi credentials through the device's shell.

    The shell echoes what it receives and the console output is logged, so
    echo is off while the PSK is sent. The command is never logged.
    """
    command = _Masked(
        f'wifi cred add -k 1 -s "{wifi_creds.ssid}" -p "{wifi_creds.psk}"'
    )
    retval, lines = _run_shell_command(console, command)
    if retval != 0:
        pytest.fail(
            f"'wifi cred add' failed with {retval}; shell said: " + " | ".join(lines)
        )
    logger.info("Stored Wi-Fi credentials")
