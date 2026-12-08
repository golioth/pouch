#
# Copyright (c) 2026 Golioth, Inc.
#
# SPDX-License-Identifier: Apache-2.0
#

import logging
import secrets
import subprocess
import time
from pathlib import Path

logger = logging.getLogger(__name__)

_PROBE_TRANSPORT_TIMEOUT_S = 2.0
_PROBE_PROCESS_TIMEOUT_S = 10.0
_PROBE_RETRY_DELAY_S = 0.5


def _text(output: bytes | str | None) -> str:
    """TimeoutExpired carries bytes even when the process ran in text mode."""
    if isinstance(output, bytes):
        return output.decode(errors="replace")
    return output or ""


def wait_until_ready(port: str, timeout_s: float = 30.0) -> None:
    """Block until an SMP server on ``port`` answers an echo request.

    Each attempt sends a fresh nonce and accepts only a reply carrying it,
    so a late reply to an earlier attempt is not taken for this one.
    Success means that an SMP server answers on the port now; it says
    nothing about which firmware that is or how far it has booted.
    Attempts and the pauses between them end at the deadline, so the probe
    returns or raises within ``timeout_s``.
    """
    deadline = time.monotonic() + timeout_s
    attempt = 0
    last_output = ""

    while True:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError(
                f"SMP server on {port} did not echo within {timeout_s:g}s. "
                f"Last smpmgr output: {last_output}"
            )

        attempt += 1
        nonce = secrets.token_hex(8)
        try:
            result = subprocess.run(
                [
                    "smpmgr",
                    "--port",
                    port,
                    "--timeout",
                    str(_PROBE_TRANSPORT_TIMEOUT_S),
                    "os",
                    "echo",
                    nonce,
                ],
                check=False,
                capture_output=True,
                text=True,
                errors="replace",
                timeout=min(_PROBE_PROCESS_TIMEOUT_S, remaining),
            )
            last_output = (result.stdout + result.stderr).strip()
            if (
                result.returncode == 0
                and nonce in last_output
                and time.monotonic() < deadline
            ):
                logger.info("SMP server on %s ready (attempt %d)", port, attempt)
                return
        except subprocess.TimeoutExpired as error:
            last_output = (
                (_text(error.stdout) + _text(error.stderr)).strip()
                or last_output
                or f"smpmgr did not finish within {error.timeout:g}s"
            )

        logger.info("SMP server on %s not ready (attempt %d)", port, attempt)
        time.sleep(max(0.0, min(_PROBE_RETRY_DELAY_S, deadline - time.monotonic())))


def upload_credentials(
    port: str, creds_dir: Path, remote_dir: str = "/lfs1/credentials"
) -> None:
    """Upload ``crt.der`` and ``key.der`` from ``creds_dir`` once SMP answers."""
    wait_until_ready(port)

    logger.info("Uploading credentials via smpmgr")
    for name in ("crt.der", "key.der"):
        remote_path = f"{remote_dir}/{name}"
        subprocess.run(
            [
                "smpmgr",
                "--port",
                port,
                "file",
                "upload",
                str(creds_dir / name),
                remote_path,
            ],
            check=True,
        )
        logger.info("Uploaded %s -> %s", name, remote_path)


def reset(port: str) -> None:
    logger.info("Resetting device")
    subprocess.run(["smpmgr", "--port", port, "os", "reset"], check=True)
