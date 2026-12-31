"""Device Information Service conformance tests from DIS.TS.p6."""

import pytest

from ble_common.ggit import (
    PROP_READ,
    AttChannel,
    CharacteristicSpec,
    run_characteristic_ggit,
    run_service_ggit,
)
from ble_common.phone import (
    DEVICE_INFORMATION,
    FIRMWARE_REVISION,
    MANUFACTURER_NAME,
    MODEL_NUMBER,
    SERIAL_NUMBER,
    SYSTEM_ID,
)
from ble_common.steps import pair

pytestmark = pytest.mark.asyncio


def _require_text(value: bytes) -> None:
    try:
        text = value.decode("utf-8")
    except UnicodeDecodeError as error:
        raise AssertionError(f"value is not UTF-8: {value.hex()}") from error
    assert bool(text) and "\x00" not in text, f"value is not a non-empty string: {value.hex()}"


async def _dis_phone(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    return phone


async def _check_characteristic(pump, new_phone, spec: CharacteristicSpec):
    phone = await _dis_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    return await run_characteristic_ggit(channel, DEVICE_INFORMATION, spec)


async def _check_string(pump, new_phone, uuid) -> None:
    spec = CharacteristicSpec(uuid=uuid, properties=PROP_READ, validate_value=_require_text)
    await _check_characteristic(pump, new_phone, spec)


@pytest.mark.tc("DIS/SR/SGGIT/SER/BV-01-C")
async def test_DIS_SR_SGGIT_SER_BV_01_C(pump, new_phone):
    """DIS.TS.p6 §4.3 Table 4.2; DIS 1.1 §2. Device Information is one primary service; GATT discovery passes."""
    phone = await _dis_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    await run_service_ggit(
        channel,
        DEVICE_INFORMATION,
        unique=True,
        mandatory_characteristics=(
            MANUFACTURER_NAME,
            MODEL_NUMBER,
            SERIAL_NUMBER,
            FIRMWARE_REVISION,
            SYSTEM_ID,
        ),
    )


@pytest.mark.tc("DIS/SR/SGGIT/CHA/BV-01-C")
async def test_DIS_SR_SGGIT_CHA_BV_01_C(pump, new_phone):
    """DIS.TS.p6 §4.3 Table 4.2; DIS 1.1 §3.1. Manufacturer Name String is discoverable and readable."""
    await _check_string(pump, new_phone, MANUFACTURER_NAME)


@pytest.mark.tc("DIS/SR/SGGIT/CHA/BV-02-C")
async def test_DIS_SR_SGGIT_CHA_BV_02_C(pump, new_phone):
    """DIS.TS.p6 §4.3 Table 4.2; DIS 1.1 §3.2. Model Number String is discoverable and readable."""
    await _check_string(pump, new_phone, MODEL_NUMBER)


@pytest.mark.tc("DIS/SR/SGGIT/CHA/BV-03-C")
async def test_DIS_SR_SGGIT_CHA_BV_03_C(pump, new_phone):
    """DIS.TS.p6 §4.3 Table 4.2; DIS 1.1 §3.3. Serial Number String is discoverable and readable."""
    await _check_string(pump, new_phone, SERIAL_NUMBER)


@pytest.mark.tc("DIS/SR/SGGIT/CHA/BV-05-C")
async def test_DIS_SR_SGGIT_CHA_BV_05_C(pump, new_phone):
    """DIS.TS.p6 §4.3 Table 4.2; DIS 1.1 §3.5. Firmware Revision String is discoverable and readable."""
    await _check_string(pump, new_phone, FIRMWARE_REVISION)


@pytest.mark.tc("DIS/SR/SGGIT/CHA/BV-07-C")
async def test_DIS_SR_SGGIT_CHA_BV_07_C(pump, new_phone):
    """DIS.TS.p6 §4.3 Table 4.2; DIS 1.1 §3.7. System ID is a discoverable and readable eight-octet value."""
    spec = CharacteristicSpec(
        uuid=SYSTEM_ID,
        properties=PROP_READ,
        value_length=8,
    )
    await _check_characteristic(pump, new_phone, spec)
