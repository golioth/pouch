#
# Copyright (c) 2026 Golioth, Inc.
#
# SPDX-License-Identifier: Apache-2.0
#

import re

import pytest
from twister_harness.device.device_adapter import DeviceAdapter

pytestmark = pytest.mark.anyio

# LittleFS logs an error when it formats the blank flash of a new simulation
ERROR = r"<err> (?!littlefs: .*Corrupted dir pair)"


def read_until(dut: DeviceAdapter, regex: str):
    """Read up to a line matching regex, failing at the first error instead."""
    line = dut.readlines_until(regex=f"(?:{regex})|{ERROR}")[-1]
    assert re.search(regex, line), line


async def test_gateway_starts_without_credentials(dut: DeviceAdapter):
    read_until(dut, "Bluetooth initialized")


async def test_peripheral_uplinks_are_discarded(dut: DeviceAdapter):
    for _ in range(2):
        read_until(dut, r"Cloud disabled, discarding \d+ bytes of peripheral data")
