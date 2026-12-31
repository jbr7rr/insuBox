"""Device Information Service conformance tests from DIS.TS.p6."""

import pytest

from ble_common.ggit import (
    PROP_READ,
    AttChannel,
    CharacteristicSpec,
    require,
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
    require(bool(text) and "\x00" not in text, f"value is not a non-empty string: {value.hex()}")


def _require_system_id(value: bytes) -> None:
    require(len(value) == 8, f"System ID is {len(value)} octets, expected 8")


async def _dis_phone(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    return phone


def _string_spec(uuid) -> CharacteristicSpec:
    return CharacteristicSpec(
        uuid=uuid,
        properties=PROP_READ,
        value_length="variable",
        validate_value=_require_text,
    )


@pytest.mark.tc("DIS/SR/SGGIT/SER/BV-01-C")
async def test_DIS_SR_SGGIT_SER_BV_01_C(pump, new_phone):
    """DIS.TS.p6 §4.3 Table 4.2; DIS 1.1 §2. Device Information is one primary service; GATT discovery passes."""
    # setup
    phone = await _dis_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    # procedure: GATT.TS.p26 §6.3.1 SGGIT/SER
    result = await run_service_ggit(channel, DEVICE_INFORMATION, unique=True)
    # verdict
    assert len(result.instances) == 1
    instance = result.instances[0]
    assert result.discovered_ranges == [(instance.start_handle, instance.end_handle)]


@pytest.mark.tc("DIS/SR/SGGIT/CHA/BV-01-C")
async def test_DIS_SR_SGGIT_CHA_BV_01_C(pump, new_phone):
    """DIS.TS.p6 §4.3 Table 4.2; DIS 1.1 §3.1. Manufacturer Name String is discoverable and readable."""
    # setup
    phone = await _dis_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    # procedure: GATT.TS.p26 §6.3.2 SGGIT/CHA
    results = await run_characteristic_ggit(
        channel, DEVICE_INFORMATION, _string_spec(MANUFACTURER_NAME)
    )
    # verdict
    assert len(results) == 1
    assert results[0].value is not None
    assert len(results[0].uuid_values) == 2


@pytest.mark.tc("DIS/SR/SGGIT/CHA/BV-02-C")
async def test_DIS_SR_SGGIT_CHA_BV_02_C(pump, new_phone):
    """DIS.TS.p6 §4.3 Table 4.2; DIS 1.1 §3.2. Model Number String is discoverable and readable."""
    # setup
    phone = await _dis_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    # procedure: GATT.TS.p26 §6.3.2 SGGIT/CHA
    results = await run_characteristic_ggit(
        channel, DEVICE_INFORMATION, _string_spec(MODEL_NUMBER)
    )
    # verdict
    assert len(results) == 1
    assert results[0].value is not None
    assert len(results[0].uuid_values) == 2


@pytest.mark.tc("DIS/SR/SGGIT/CHA/BV-03-C")
async def test_DIS_SR_SGGIT_CHA_BV_03_C(pump, new_phone):
    """DIS.TS.p6 §4.3 Table 4.2; DIS 1.1 §3.3. Serial Number String is discoverable and readable."""
    # setup
    phone = await _dis_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    # procedure: GATT.TS.p26 §6.3.2 SGGIT/CHA
    results = await run_characteristic_ggit(
        channel, DEVICE_INFORMATION, _string_spec(SERIAL_NUMBER)
    )
    # verdict
    assert len(results) == 1
    assert results[0].value is not None
    assert len(results[0].uuid_values) == 2


@pytest.mark.tc("DIS/SR/SGGIT/CHA/BV-05-C")
async def test_DIS_SR_SGGIT_CHA_BV_05_C(pump, new_phone):
    """DIS.TS.p6 §4.3 Table 4.2; DIS 1.1 §3.5. Firmware Revision String is discoverable and readable."""
    # setup
    phone = await _dis_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    # procedure: GATT.TS.p26 §6.3.2 SGGIT/CHA
    results = await run_characteristic_ggit(
        channel, DEVICE_INFORMATION, _string_spec(FIRMWARE_REVISION)
    )
    # verdict
    assert len(results) == 1
    assert results[0].value is not None
    assert len(results[0].uuid_values) == 2


@pytest.mark.tc("DIS/SR/SGGIT/CHA/BV-07-C")
async def test_DIS_SR_SGGIT_CHA_BV_07_C(pump, new_phone):
    """DIS.TS.p6 §4.3 Table 4.2; DIS 1.1 §3.7. System ID is a discoverable and readable eight-octet value."""
    # setup
    phone = await _dis_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    spec = CharacteristicSpec(
        uuid=SYSTEM_ID,
        properties=PROP_READ,
        value_length=8,
        validate_value=_require_system_id,
    )
    # procedure: GATT.TS.p26 §6.3.2 SGGIT/CHA
    results = await run_characteristic_ggit(channel, DEVICE_INFORMATION, spec)
    # verdict
    assert len(results) == 1
    assert results[0].value is not None
    assert len(results[0].value) == 8
    assert len(results[0].uuid_values) == 2
