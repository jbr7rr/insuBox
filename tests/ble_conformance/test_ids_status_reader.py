"""Insulin Delivery Service Status Reader conformance tests from IDS.TS.p1 §4.6."""

import struct

import pytest

from ble_common.ggit import (
    CCCD,
    AttChannel,
    find_characteristic,
    read_attribute,
    write_characteristic_value,
)
from ble_common.phone import (
    IDD_COMMAND,
    IDD_COMMAND_DATA,
    IDD_STATUS,
    IDD_STATUS_CHANGED,
    IDD_STATUS_READER,
    INSULIN_DELIVERY_SERVICE,
)
from ble_common.steps import (
    STOP,
    ask,
    clear_alarms,
    get_ready,
    le16,
    pair,
    raise_alarm,
    units,
    wait_until,
)

pytestmark = pytest.mark.asyncio

RESPONSE_CODE = 0x0303
RESET_STATUS = 0x030C
GET_ACTIVE_BOLUS_IDS = 0x0330
GET_ACTIVE_BOLUS_IDS_RESPONSE = 0x033F
GET_ACTIVE_BOLUS_DELIVERY = 0x0356
GET_ACTIVE_BOLUS_DELIVERY_RESPONSE = 0x0359
GET_ACTIVE_BASAL_RATE = 0x0365
GET_ACTIVE_BASAL_RATE_RESPONSE = 0x036A
GET_TOTAL_DAILY_INSULIN = 0x0395
GET_TOTAL_DAILY_INSULIN_RESPONSE = 0x039A
GET_DELIVERED_INSULIN = 0x03C0
GET_DELIVERED_INSULIN_RESPONSE = 0x03CF

SUCCESS = 0x0F
OP_CODE_NOT_SUPPORTED = 0x70
INVALID_OPERAND = 0x71
PROCEDURE_NOT_APPLICABLE = 0x74

PROGRAMMED = 0x0F
DELIVERED = 0x3C
RFU_BOLUS_VALUE_SELECTION = 0x55
BOLUS_AMOUNT = 2.0
BASAL_RATE = 1.0
OCCLUSION = 0x003C
ACTIVE_BOLUS_CHANGED = 0x0040


def _op(code):
    return struct.pack("<H", code)


def _response_code(opcode, code):
    return _op(RESPONSE_CODE) + _op(opcode) + bytes([code])


def _sfloat(raw):
    value = int.from_bytes(raw, "little")
    assert value not in (0x07FE, 0x07FF, 0x0800, 0x0801, 0x0802), "SFLOAT is a special value"
    mantissa = value & 0x0FFF
    exponent = value >> 12
    if exponent >= 8:
        exponent -= 16
    if mantissa & 0x0800:
        mantissa -= 0x1000
    return mantissa * 10**exponent


def _float32(raw):
    value = int.from_bytes(raw, "little")
    mantissa = value & 0xFFFFFF
    exponent = (value >> 24) & 0xFF
    if exponent >= 128:
        exponent -= 256
    if mantissa & 0x800000:
        mantissa -= 0x1000000
    assert mantissa not in (0x7FFFFF, 0x800000, 0x800001), "FLOAT is a special value"
    return mantissa * 10**exponent


async def _ids_phone(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    return phone


async def _located(channel, uuid):
    located = await find_characteristic(channel, INSULIN_DELIVERY_SERVICE, uuid)
    assert len(located) == 1, f"expected one {uuid.to_hex_str()} characteristic, found {len(located)}"
    return located[0]


def _cccd(located):
    matches = [descriptor.handle for descriptor in located.descriptors if descriptor.uuid == CCCD]
    assert len(matches) == 1, "expected one CCCD descriptor"
    return matches[0]


async def _configure_indication(channel, located):
    await write_characteristic_value(channel, _cccd(located), b"\x02\x00")


def _drain(queue):
    while not queue.empty():
        queue.get_nowait()


def _active_bolus_ids(payload):
    assert payload[:2] == _op(GET_ACTIVE_BOLUS_IDS_RESPONSE), (
        f"Get Active Bolus IDs response 0x{payload.hex()}, expected op code 0x033F"
    )
    assert len(payload) >= 3, f"Get Active Bolus IDs response is too short: 0x{payload.hex()}"
    count = payload[2]
    assert len(payload) == 3 + 2 * count, (
        f"Get Active Bolus IDs response has {len(payload)} octets, expected {3 + 2 * count} for {count} boluses"
    )
    return [int.from_bytes(payload[3 + 2 * i : 5 + 2 * i], "little") for i in range(count)]


async def _acquire_active_bolus_id(reader):
    response = await ask(reader, _op(GET_ACTIVE_BOLUS_IDS))
    ids = _active_bolus_ids(response)
    assert ids, "Get Active Bolus IDs did not report an active bolus"
    return ids[0]


async def _status_flag(characteristic, mask):
    value = bytes(await characteristic.read_value())
    return bool(int.from_bytes(value, "little") & mask)


async def _reset_status(reader, flags):
    response = await ask(reader, _op(RESET_STATUS) + le16(flags))
    expected = _response_code(RESET_STATUS, SUCCESS)
    assert response == expected, f"Reset Status response 0x{response.hex()}, expected 0x{expected.hex()}"


async def _prepare_active_bolus(pump, phone, reader):
    await get_ready(pump, phone)
    status_changed = await phone.characteristic(IDD_STATUS_CHANGED)
    if await _status_flag(status_changed, ACTIVE_BOLUS_CHANGED):
        await _reset_status(reader, ACTIVE_BOLUS_CHANGED)
    await pump.command(f"ib bolus {BOLUS_AMOUNT:g}", r"[Dd]ispatched")
    await wait_until(lambda: _status_flag(status_changed, ACTIVE_BOLUS_CHANGED), True)


async def _cancel_bolus(pump, bolus_id):
    await pump.command(f"ib dispatch CancelBolus {bolus_id}", r"Dispatched CancelBolus")


async def _therapy_state(phone):
    characteristic = await phone.characteristic(IDD_STATUS)
    value = bytes(await characteristic.read_value())
    return value[0]


async def _stop_therapy(pump, phone):
    await pump.command("ib dispatch StopTherapy", r"Dispatched StopTherapy")
    await wait_until(lambda: _therapy_state(phone), STOP)


def _check_bolus_delivery_response(payload, bolus_id):
    assert payload[:2] == _op(GET_ACTIVE_BOLUS_DELIVERY_RESPONSE), (
        f"Get Active Bolus Delivery response 0x{payload.hex()}, expected op code 0x0359"
    )
    assert len(payload) >= 12, f"Get Active Bolus Delivery response is too short: 0x{payload.hex()}"
    flags = payload[2]
    assert flags & ~0x1F == 0, f"Active Bolus Delivery Flags 0x{flags:02x} has RFU bits set"
    assert int.from_bytes(payload[3:5], "little") == bolus_id, (
        f"Active Bolus Delivery Bolus ID {int.from_bytes(payload[3:5], 'little')}, expected {bolus_id}"
    )
    bolus_type = payload[5]
    assert bolus_type in (0x0F, 0x33, 0x3C, 0x55), f"Active Bolus Delivery type 0x{bolus_type:02x} is invalid"
    fast = _sfloat(payload[6:8])
    extended = _sfloat(payload[8:10])
    duration = int.from_bytes(payload[10:12], "little")
    offset = 12
    if flags & 0x01:
        assert len(payload) >= offset + 2, "Bolus Delay Time is missing from the response"
        offset += 2
    if flags & 0x02:
        assert len(payload) >= offset + 1, "Bolus Template Number is missing from the response"
        offset += 1
    if flags & 0x04:
        assert len(payload) >= offset + 1, "Bolus Activation Type is missing from the response"
        assert payload[offset] in (0x0F, 0x33, 0x3C, 0x55, 0x5A), "Bolus Activation Type is invalid"
        offset += 1
    assert len(payload) == offset, (
        f"Get Active Bolus Delivery response has {len(payload)} octets, expected {offset}"
    )
    if bolus_type == 0x33:
        assert extended == 0, f"Fast bolus has extended amount {extended}"
        assert duration == 0, f"Fast bolus has duration {duration}"
    return fast


@pytest.mark.tc("IDS/SEN/RCP/BV-01-C")
async def test_IDS_SEN_RCP_BV_01_C(pump, new_phone):
    """IDS.TS.p1 §4.6; IDS 1.0.1 §3.6.2.1. Reset Status indicates updated flags before its CP response."""
    # setup: 4.2 ATT bearer, configured Status Reader CP and Status Changed indications, flags set
    phone = await _ids_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    reader = await _located(channel, IDD_STATUS_READER)
    status_changed = await _located(channel, IDD_STATUS_CHANGED)
    await _configure_indication(channel, reader)
    await raise_alarm(pump, OCCLUSION)

    async def has_status_flags():
        value = await read_attribute(channel, status_changed.declaration.value_handle)
        return int.from_bytes(value, "little") != 0

    try:
        await wait_until(has_status_flags, True)
        await _configure_indication(channel, status_changed)
        # procedure: read flags, write Reset Status with all flags set
        _drain(channel.indications)
        value = await read_attribute(channel, status_changed.declaration.value_handle)
        assert int.from_bytes(value, "little") != 0, "IDD Status Changed Flags field is not set before Reset Status"
        request = _op(RESET_STATUS) + le16(0x00FF)
        await write_characteristic_value(channel, reader.declaration.value_handle, request)
        first_handle, first_value = await channel.next_indication()
        # verdict: updated Status Changed indication first, then the CP response
        assert first_handle == status_changed.declaration.value_handle, (
            "no IDD Status Changed indication before the Reset Status response"
        )
        assert first_value == b"\x00\x00", (
            f"IDD Status Changed indication 0x{first_value.hex()}, expected 0x0000"
        )
        second_handle, second_value = await channel.next_indication()
        assert second_handle == reader.declaration.value_handle, (
            f"expected IDD Status Reader CP response indication, got handle 0x{second_handle:04x}"
        )
        expected = _response_code(RESET_STATUS, SUCCESS)
        assert second_value == expected, (
            f"Reset Status response 0x{second_value.hex()}, expected 0x{expected.hex()}"
        )
        remaining = await read_attribute(channel, status_changed.declaration.value_handle)
        assert remaining == b"\x00\x00", f"IDD Status Changed flags 0x{remaining.hex()}, expected 0x0000"
    finally:
        await clear_alarms(pump, OCCLUSION)


@pytest.mark.tc("IDS/SEN/RCP/BV-02-C")
async def test_IDS_SEN_RCP_BV_02_C(pump, new_phone):
    """IDS.TS.p1 §4.6.1 Table 4.7; IDS 1.0.1 §3.6.2.2. Get Active Bolus IDs reports one active bolus."""
    # setup: 4.2.2 preamble and one active bolus
    phone = await _ids_phone(pump, new_phone)
    reader = await phone.subscribe(IDD_STATUS_READER)
    await _prepare_active_bolus(pump, phone, reader)
    # procedure
    response = await ask(reader, _op(GET_ACTIVE_BOLUS_IDS))
    # cleanup
    ids = _active_bolus_ids(response)
    if ids:
        await _cancel_bolus(pump, ids[0])
    # verdict
    assert len(ids) == 1, f"Get Active Bolus IDs reported {len(ids)} active boluses, expected 1"


@pytest.mark.tc("IDS/SEN/RCP/BV-04-C")
async def test_IDS_SEN_RCP_BV_04_C(pump, new_phone):
    """IDS.TS.p1 §4.6.2 Table 4.8; IDS 1.0.1 §3.6.2.3. Programmed bolus delivery details match the active bolus."""
    # setup: 4.2.2 preamble and active bolus ID acquired with Get Active Bolus IDs
    phone = await _ids_phone(pump, new_phone)
    reader = await phone.subscribe(IDD_STATUS_READER)
    await _prepare_active_bolus(pump, phone, reader)
    bolus_id = await _acquire_active_bolus_id(reader)
    # procedure: Bolus Value Selection set to Programmed
    request = _op(GET_ACTIVE_BOLUS_DELIVERY) + le16(bolus_id) + bytes([PROGRAMMED])
    response = await ask(reader, request)
    await _cancel_bolus(pump, bolus_id)
    # verdict
    programmed = _check_bolus_delivery_response(response, bolus_id)
    assert programmed == pytest.approx(BOLUS_AMOUNT, abs=0.02), (
        f"Programmed bolus amount {programmed}, expected {BOLUS_AMOUNT}"
    )


@pytest.mark.tc("IDS/SEN/RCP/BV-05-C")
async def test_IDS_SEN_RCP_BV_05_C(pump, new_phone):
    """IDS.TS.p1 §4.6.2 Table 4.8; IDS 1.0.1 §3.6.2.3. Delivered bolus delivery details match the active bolus."""
    # setup: 4.2.2 preamble and active bolus ID acquired with Get Active Bolus IDs
    phone = await _ids_phone(pump, new_phone)
    reader = await phone.subscribe(IDD_STATUS_READER)
    await _prepare_active_bolus(pump, phone, reader)
    bolus_id = await _acquire_active_bolus_id(reader)
    # procedure: Bolus Value Selection set to Delivered
    request = _op(GET_ACTIVE_BOLUS_DELIVERY) + le16(bolus_id) + bytes([DELIVERED])
    response = await ask(reader, request)
    await _cancel_bolus(pump, bolus_id)
    # verdict
    delivered = _check_bolus_delivery_response(response, bolus_id)
    assert 0 <= delivered <= BOLUS_AMOUNT + 0.02, (
        f"Delivered bolus amount {delivered} is outside 0..{BOLUS_AMOUNT}"
    )


@pytest.mark.tc("IDS/SEN/RCP/BV-06-C")
async def test_IDS_SEN_RCP_BV_06_C(pump, new_phone):
    """IDS.TS.p1 §4.6.2; IDS 1.0.1 §3.6.2.4. Get Active Basal Rate Delivery reports the active profile rate."""
    # setup: 4.2.2 preamble and an active programmed basal rate
    phone = await _ids_phone(pump, new_phone)
    reader = await phone.subscribe(IDD_STATUS_READER)
    commands = await phone.subscribe(IDD_COMMAND)
    await phone.subscribe(IDD_COMMAND_DATA)
    await get_ready(pump, phone)
    profile = bytes([0xCC, 0x0F, 0x01, 0x01, 0x01]) + le16(1440) + units(BASAL_RATE)
    response = await ask(commands, profile)
    expected_profile = bytes.fromhex("F00F 01 01 01")
    assert response == expected_profile, (
        f"basal profile write response 0x{response.hex()}, expected 0x{expected_profile.hex()}"
    )
    # procedure
    response = await ask(reader, _op(GET_ACTIVE_BASAL_RATE))
    # verdict
    assert response[:2] == _op(GET_ACTIVE_BASAL_RATE_RESPONSE), (
        f"Get Active Basal Rate Delivery response 0x{response.hex()}, expected op code 0x036A"
    )
    assert len(response) >= 6, f"Get Active Basal Rate Delivery response is too short: 0x{response.hex()}"
    flags = response[2]
    assert flags & ~0x07 == 0, f"Active Basal Rate Delivery Flags 0x{flags:02x} has RFU bits set"
    assert response[3] == 1, f"Active Basal Rate Profile Template Number {response[3]}, expected 1"
    rate = _sfloat(response[4:6])
    assert rate == pytest.approx(BASAL_RATE, abs=0.01), f"Active basal rate {rate}, expected {BASAL_RATE}"
    offset = 6
    if flags & 0x01:
        assert len(response) >= offset + 7, "TBR fields are missing from the response"
        assert response[offset] in (0x0F, 0x33, 0x3C), "TBR Type is invalid"
        offset += 7
    if flags & 0x02:
        assert flags & 0x01, "TBR Template Number is present without TBR Present"
        offset += 1
    if flags & 0x04:
        assert len(response) >= offset + 1, "Basal Delivery Context is missing from the response"
        assert response[offset] in (0x0F, 0x33, 0x3C, 0x55), "Basal Delivery Context is invalid"
        offset += 1
    assert len(response) == offset, (
        f"Get Active Basal Rate Delivery response has {len(response)} octets, expected {offset}"
    )


@pytest.mark.tc("IDS/SEN/RCP/BV-07-C")
async def test_IDS_SEN_RCP_BV_07_C(pump, new_phone):
    """IDS.TS.p1 §4.6.2; IDS 1.0.1 §3.6.2.5. Total Daily Insulin reports bolus, basal and combined SFLOAT totals."""
    # setup: 4.2.2 preamble
    phone = await _ids_phone(pump, new_phone)
    reader = await phone.subscribe(IDD_STATUS_READER)
    # procedure
    response = await ask(reader, _op(GET_TOTAL_DAILY_INSULIN))
    # verdict
    assert response[:2] == _op(GET_TOTAL_DAILY_INSULIN_RESPONSE), (
        f"Get Total Daily Insulin response 0x{response.hex()}, expected op code 0x039A"
    )
    assert len(response) == 8, f"Get Total Daily Insulin response is {len(response)} octets, expected 8"
    bolus = _sfloat(response[2:4])
    basal = _sfloat(response[4:6])
    total = _sfloat(response[6:8])
    assert bolus >= 0 and basal >= 0 and total >= 0, "Total daily insulin values must not be negative"
    assert total == pytest.approx(bolus + basal, abs=0.05), (
        f"Total daily insulin {total} does not match bolus {bolus} + basal {basal}"
    )


@pytest.mark.tc("IDS/SEN/RCP/BV-09-C")
async def test_IDS_SEN_RCP_BV_09_C(pump, new_phone):
    """IDS.TS.p1 §4.6.3 Table 4.10; IDS 1.0.1 §3.6.2.7. Get Delivered Insulin returns two FLOAT amounts."""
    # setup: 4.2.2 preamble
    phone = await _ids_phone(pump, new_phone)
    reader = await phone.subscribe(IDD_STATUS_READER)
    # procedure
    response = await ask(reader, _op(GET_DELIVERED_INSULIN))
    # verdict
    assert response[:2] == _op(GET_DELIVERED_INSULIN_RESPONSE), (
        f"Get Delivered Insulin response 0x{response.hex()}, expected op code 0x03CF"
    )
    assert len(response) == 10, f"Get Delivered Insulin response is {len(response)} octets, expected 10"
    bolus = _float32(response[2:6])
    basal = _float32(response[6:10])
    assert bolus >= 0 and basal >= 0, "Delivered insulin values must not be negative"


@pytest.mark.tc("IDS/SEN/RCPE/BI-01-C")
async def test_IDS_SEN_RCPE_BI_01_C(pump, new_phone):
    """IDS.TS.p1 §4.6.4 Table 4.11; IDS 1.0.1 §3.6.2.3. Get Active Bolus Delivery rejects an inactive bolus ID."""
    # setup: 4.2.2 preamble; find an inactive bolus ID from the active list
    phone = await _ids_phone(pump, new_phone)
    reader = await phone.subscribe(IDD_STATUS_READER)
    active_ids = _active_bolus_ids(await ask(reader, _op(GET_ACTIVE_BOLUS_IDS)))
    inactive_id = 0xFFFF if 0xFFFF not in active_ids else 0xFFFE
    # procedure
    request = _op(GET_ACTIVE_BOLUS_DELIVERY) + le16(inactive_id) + bytes([PROGRAMMED])
    response = await ask(reader, request)
    # verdict
    expected = _response_code(GET_ACTIVE_BOLUS_DELIVERY, PROCEDURE_NOT_APPLICABLE)
    assert response == expected, f"Get Active Bolus Delivery response 0x{response.hex()}, expected 0x{expected.hex()}"


@pytest.mark.tc("IDS/SEN/RCPE/BI-02-C")
async def test_IDS_SEN_RCPE_BI_02_C(pump, new_phone):
    """IDS.TS.p1 §4.6.4; IDS 1.0.1 §3.6.2.3. Get Active Bolus Delivery rejects an RFU Bolus Value Selection."""
    # setup: 4.2.2 preamble and an active bolus ID acquired with Get Active Bolus IDs
    phone = await _ids_phone(pump, new_phone)
    reader = await phone.subscribe(IDD_STATUS_READER)
    await _prepare_active_bolus(pump, phone, reader)
    bolus_id = await _acquire_active_bolus_id(reader)
    # procedure: RFU Bolus Value Selection
    request = _op(GET_ACTIVE_BOLUS_DELIVERY) + le16(bolus_id) + bytes([RFU_BOLUS_VALUE_SELECTION])
    response = await ask(reader, request)
    await _cancel_bolus(pump, bolus_id)
    # verdict
    expected = _response_code(GET_ACTIVE_BOLUS_DELIVERY, INVALID_OPERAND)
    assert response == expected, f"Get Active Bolus Delivery response 0x{response.hex()}, expected 0x{expected.hex()}"


@pytest.mark.tc("IDS/SEN/RCPE/BI-03-C")
async def test_IDS_SEN_RCPE_BI_03_C(pump, new_phone):
    """IDS.TS.p1 §4.6.4; IDS 1.0.1 §3.6.2.4. Get Active Basal Rate Delivery is not applicable without active basal."""
    # setup: 4.2.2 preamble and no active basal rate
    phone = await _ids_phone(pump, new_phone)
    reader = await phone.subscribe(IDD_STATUS_READER)
    await _stop_therapy(pump, phone)
    # procedure
    response = await ask(reader, _op(GET_ACTIVE_BASAL_RATE))
    # verdict
    expected = _response_code(GET_ACTIVE_BASAL_RATE, PROCEDURE_NOT_APPLICABLE)
    assert response == expected, f"Get Active Basal Rate Delivery response 0x{response.hex()}, expected 0x{expected.hex()}"


@pytest.mark.tc("IDS/SEN/RCPE/BI-05-C")
async def test_IDS_SEN_RCPE_BI_05_C(pump, new_phone):
    """IDS.TS.p1 §4.6.4; IDS 1.0.1 §3.11.4. An RFU Status Reader CP Op Code returns Op Code not supported."""
    # setup: 4.2.2 preamble
    phone = await _ids_phone(pump, new_phone)
    reader = await phone.subscribe(IDD_STATUS_READER)
    # procedure: Op Code from the RFU range
    opcode = 0x0505
    response = await ask(reader, _op(opcode))
    # verdict
    expected = _response_code(opcode, OP_CODE_NOT_SUPPORTED)
    assert response == expected, f"Status Reader CP response 0x{response.hex()}, expected 0x{expected.hex()}"
