#
# Copyright (c) 2026 Golioth, Inc.
#
# SPDX-License-Identifier: Apache-2.0
#

import os
import sys
from collections.abc import AsyncGenerator
from pathlib import Path

sys.path.insert(
    0, str(Path(__file__).resolve().parents[4] / "scripts" / "pytest-pouch")
)
sys.path.insert(0, str(Path(os.environ["ZEPHYR_BASE"]) / "scripts" / "west_commands"))

pytest_plugins = ["pytest_pouch.plugin"]

import pytest
from pytest_pouch.plugin import generate_device_credentials
from runners.core import BuildConfiguration
from twister_harness.device.device_adapter import DeviceAdapter
from twister_harness.twister_harness_config import TwisterHarnessConfig

PERIPHERAL_IMAGE = "peripheral_ble_gatt_example_0"


def determine_scope(fixture_name, config):
    if dut_scope := config.getoption("--dut-scope", None):
        return dut_scope
    return "function"


@pytest.fixture(scope="module")
async def peripheral_creds(twister_harness_config: TwisterHarnessConfig, creds_dir, ca):
    """Sign the peripheral's identity with the local CA; nothing reaches the cloud."""
    build_dir = twister_harness_config.devices[0].build_dir
    peripheral_build_conf = BuildConfiguration(str(build_dir / PERIPHERAL_IMAGE))

    await generate_device_credentials(
        creds_dir,
        device_name="cloud-off-peripheral",
        project_id="cloud-off",
        ca_key=ca.key,
        ca_cert=ca.cert,
        crt_der_name=peripheral_build_conf["CONFIG_EXAMPLE_POUCH_DEVICE_CRT_FILENAME"],
        key_der_name=peripheral_build_conf["CONFIG_EXAMPLE_POUCH_DEVICE_KEY_FILENAME"],
    )


@pytest.fixture(scope=determine_scope)
async def dut(
    peripheral_creds, request: pytest.FixtureRequest, device_object: DeviceAdapter
) -> AsyncGenerator[DeviceAdapter, None]:
    """Return launched device - with run application."""
    device_object.initialize_log_files(request.node.name)
    try:
        # 'west flash' launches every BabbleSim domain, not just zephyr.exe
        device_object.command = [
            device_object.west,
            "flash",
            "-d",
            str(device_object.device_config.build_dir),
        ]
        device_object.process_kwargs["cwd"] = str(device_object.device_config.build_dir)

        device_object.launch()
        yield device_object
    finally:
        device_object.close()
