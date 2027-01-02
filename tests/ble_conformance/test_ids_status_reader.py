"""Insulin Delivery Service Status Reader conformance tests from IDS.TS.p1 §4.6."""

import struct

import pytest

from ble_common.ggit import (
    AttChannel,
    configure_cccd,
    find_single_characteristic,
    read_attribute,
    write_characteristic_value,
)
from ble_common.phone import (
    IDD_COMMAND,
    IDD_COMMAND_DATA,
    IDD_STATUS_CHANGED,
    IDD_STATUS_READER,
    INSULIN_DELIVERY_SERVICE,
)
from ble_common.steps import (
    ask,
    clear_alarms,
    get_ready,
    le16,
    paired_phone,
    raise_alarm,
    sfloat,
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
SMALL_BOLUS_AMOUNT = 0.1
BASAL_RATE = 1.0
OCCLUSION = 0x003C
ACTIVE_BOLUS_CHANGED = 0x0040
MAX_DELIVERED_INSULIN = 80_000.0
# Both `ib status` and the SFLOAT response round delivered amounts to 0.01 U.
PROGRESS_ROUNDING_TOLERANCE = 0.01
# SFLOAT encodes 0.10 IU at 0.0001 IU resolution; allow 0.001 IU for float conversion.
TOTAL_DAILY_TOLERANCE = 0.001
BOLUS_PROGRESS_PATTERN = (
    r"Last bolus: (?:none|delivered=([0-9]+\.[0-9]{2}) / ([0-9]+\.[0-9]{2}) U, completed=(true|false))"
)


def _op(code):
    return struct.pack("<H", code)


def _response_code(opcode, code):
    return _op(RESPONSE_CODE) + _op(opcode) + bytes([code])


def _float32(raw):
    value = int.from_bytes(raw, "little")
    mantissa = value & 0xFFFFFF
    assert mantissa not in (0x7FFFFE, 0x7FFFFF, 0x800000, 0x800001, 0x800002), (
        f"FLOAT 0x{value:08x} is a special value"
    )
    exponent = (value >> 24) & 0xFF
    if exponent >= 128:
        exponent -= 256
    if mantissa & 0x800000:
        mantissa -= 0x1000000
    return mantissa * 10**exponent


def _parse_delivered_insulin(payload):
    assert payload[:2] == _op(GET_DELIVERED_INSULIN_RESPONSE), (
        f"Get Delivered Insulin response 0x{payload.hex()}, expected op code 0x03CF"
    )
    assert len(payload) == 10, f"Get Delivered Insulin response is {len(payload)} octets, expected 10"
    bolus = _float32(payload[2:6])
    basal = _float32(payload[6:10])
    for name, amount in (("bolus", bolus), ("basal", basal)):
        assert 0 <= amount <= MAX_DELIVERED_INSULIN, (
            f"Delivered insulin {name} amount {amount} is outside 0..{MAX_DELIVERED_INSULIN:,.0f} IU"
        )
    return bolus, basal


def _parse_total_daily_insulin(payload, expected_bolus):
    assert payload[:2] == _op(GET_TOTAL_DAILY_INSULIN_RESPONSE), (
        f"Get Total Daily Insulin response 0x{payload.hex()}, expected op code 0x039A"
    )
    assert len(payload) == 8, f"Get Total Daily Insulin response is {len(payload)} octets, expected 8"
    bolus = sfloat(payload[2:4])
    basal = sfloat(payload[4:6])
    total = sfloat(payload[6:8])
    assert bolus == pytest.approx(expected_bolus, abs=TOTAL_DAILY_TOLERANCE), (
        f"Total daily bolus insulin {bolus}, expected {expected_bolus}"
    )
    assert 0 <= basal <= TOTAL_DAILY_TOLERANCE, (
        f"Total daily basal insulin {basal}, expected 0 with zero basal profile"
    )
    assert total == pytest.approx(bolus + basal, abs=TOTAL_DAILY_TOLERANCE), (
        f"Total daily insulin {total} does not match bolus {bolus} + basal {basal}"
    )
    return bolus, basal, total


async def _configure_indication(channel, located):
    disabled, enabled = await configure_cccd(channel, located, b"\x02\x00")
    assert disabled == b"\x00\x00", f"disabled CCCD read 0x{disabled.hex()}, expected 0x0000"
    assert enabled == b"\x02\x00", f"configured CCCD read 0x{enabled.hex()}, expected 0x0200"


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


async def _bolus_progress(pump):
    match = await pump.command("ib status", BOLUS_PROGRESS_PATTERN)
    if match.group(1) is None:
        return None
    return float(match.group(1)), float(match.group(2)), match.group(3) == "true"


async def _wait_for_partial_bolus(pump):
    async def is_partial():
        progress = await _bolus_progress(pump)
        return progress is not None and not progress[2] and 0 < progress[0] < progress[1]

    await wait_until(is_partial, True, timeout=10)
    return await _bolus_progress(pump)


async def _wait_for_completed_bolus(pump, amount):
    async def is_complete():
        progress = await _bolus_progress(pump)
        return (
            progress is not None
            and progress[2]
            and abs(progress[0] - amount) <= 0.01
            and abs(progress[1] - amount) <= 0.01
        )

    await wait_until(is_complete, True, timeout=10)


async def _cancel_bolus(pump, bolus_id):
    await pump.command(f"ib dispatch CancelBolus {bolus_id}", r"Dispatched CancelBolus")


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
    assert bolus_type == 0x33, f"Active Bolus Delivery type 0x{bolus_type:02x}, expected Fast (0x33)"
    fast = sfloat(payload[6:8])
    extended = sfloat(payload[8:10])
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
    assert extended == 0, f"Fast bolus has extended amount {extended}"
    assert duration == 0, f"Fast bolus has duration {duration}"
    return fast


@pytest.mark.tc("IDS/SEN/RCP/BV-01-C")
async def test_IDS_SEN_RCP_BV_01_C(pump, new_phone):
    """IDS.TS.p1 §4.6; IDS 1.0.1 §3.6.2.1. Reset Status indicates updated flags before its CP response."""
    # setup: 4.2.2 ATT bearer, configured Status Reader CP and CON/BV-01-C Status Changed indication
    phone = await paired_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    reader = await find_single_characteristic(channel, INSULIN_DELIVERY_SERVICE, IDD_STATUS_READER)
    status_changed = await find_single_characteristic(channel, INSULIN_DELIVERY_SERVICE, IDD_STATUS_CHANGED)
    await _configure_indication(channel, reader)
    await _configure_indication(channel, status_changed)
    await raise_alarm(pump, OCCLUSION)

    async def has_status_flags():
        value = await read_attribute(channel, status_changed.declaration.value_handle)
        return int.from_bytes(value, "little") != 0

    try:
        await wait_until(has_status_flags, True)
        # procedure: read flags, write Reset Status with all flags set
        _drain(channel.indications)
        value = await read_attribute(channel, status_changed.declaration.value_handle)
        assert int.from_bytes(value, "little") != 0, "IDD Status Changed Flags field is not set before Reset Status"
        request = _op(RESET_STATUS) + le16(0x00FF)
        await write_characteristic_value(channel, reader.declaration.value_handle, request)
        first_handle, first_value = await channel.next_indication()
        if first_handle == reader.declaration.value_handle:
            status_value = None
            response_value = first_value
        elif first_handle == status_changed.declaration.value_handle:
            status_value = first_value
            response_handle, response_value = await channel.next_indication()
            assert response_handle == reader.declaration.value_handle, (
                f"expected IDD Status Reader CP response indication, got handle 0x{response_handle:04x}"
            )
        else:
            assert False, (
                f"unexpected indication handle 0x{first_handle:04x}, expected IDD Status Changed "
                f"0x{status_changed.declaration.value_handle:04x} or IDD Status Reader CP "
                f"0x{reader.declaration.value_handle:04x}"
            )
        expected = _response_code(RESET_STATUS, SUCCESS)
        assert response_value == expected, (
            f"Reset Status response 0x{response_value.hex()}, expected 0x{expected.hex()}"
        )
        remaining = await read_attribute(channel, status_changed.declaration.value_handle)
        assert remaining == b"\x00\x00", f"IDD Status Changed flags 0x{remaining.hex()}, expected 0x0000"
        # verdict: updated Status Changed indication first, then the CP response
        assert status_value is not None, "no IDD Status Changed indication before the Reset Status response"
        assert status_value == b"\x00\x00", (
            f"IDD Status Changed indication 0x{status_value.hex()}, expected 0x0000"
        )
    finally:
        await clear_alarms(pump, OCCLUSION)


@pytest.mark.virtual_only
@pytest.mark.tc("IDS/SEN/RCP/BV-02-C")
async def test_IDS_SEN_RCP_BV_02_C(pump, new_phone):
    """IDS.TS.p1 §4.6.1 Table 4.7; IDS 1.0.1 §3.6.2.2. Get Active Bolus IDs reports one active bolus."""
    # setup: 4.2.2 preamble and one active bolus
    phone = await paired_phone(pump, new_phone)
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


@pytest.mark.virtual_only
@pytest.mark.tc("IDS/SEN/RCP/BV-04-C")
async def test_IDS_SEN_RCP_BV_04_C(pump, new_phone):
    """IDS.TS.p1 §4.6.2 Table 4.8; IDS 1.0.1 §3.6.2.3. Programmed bolus delivery details match the active bolus."""
    # setup: 4.2.2 preamble and active bolus ID acquired with Get Active Bolus IDs
    phone = await paired_phone(pump, new_phone)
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


@pytest.mark.virtual_only
@pytest.mark.tc("IDS/SEN/RCP/BV-05-C")
async def test_IDS_SEN_RCP_BV_05_C(pump, new_phone):
    """IDS.TS.p1 §4.6.2 Table 4.8; IDS 1.0.1 §3.6.2.3. Delivered bolus delivery details match the in-progress bolus."""
    # setup: 4.2.2 preamble and active bolus ID acquired with Get Active Bolus IDs
    phone = await paired_phone(pump, new_phone)
    reader = await phone.subscribe(IDD_STATUS_READER)
    await _prepare_active_bolus(pump, phone, reader)
    bolus_id = await _acquire_active_bolus_id(reader)
    before, requested, _ = await _wait_for_partial_bolus(pump)
    assert requested == pytest.approx(BOLUS_AMOUNT, abs=0.01)
    # procedure: Bolus Value Selection set to Delivered while progress is partial
    request = _op(GET_ACTIVE_BOLUS_DELIVERY) + le16(bolus_id) + bytes([DELIVERED])
    response = await ask(reader, request)
    after_progress = await _bolus_progress(pump)
    assert after_progress is not None, "ib status lost the in-progress bolus"
    after = after_progress[0]
    await _cancel_bolus(pump, bolus_id)
    # verdict
    delivered = _check_bolus_delivery_response(response, bolus_id)
    assert before - PROGRESS_ROUNDING_TOLERANCE <= delivered <= after + PROGRESS_ROUNDING_TOLERANCE, (
        f"Delivered bolus amount {delivered} is outside observed progress range {before}..{after}"
    )
    assert 0 < delivered < BOLUS_AMOUNT, (
        f"Delivered bolus amount {delivered} does not distinguish Delivered from 0 or Programmed"
    )


@pytest.mark.virtual_only
@pytest.mark.tc("IDS/SEN/RCP/BV-06-C")
async def test_IDS_SEN_RCP_BV_06_C(pump, new_phone):
    """IDS.TS.p1 §4.6.2; IDS 1.0.1 §3.6.2.4. Get Active Basal Rate Delivery reports the active profile rate."""
    # setup: 4.2.2 preamble and an active programmed basal rate
    phone = await paired_phone(pump, new_phone)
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
    rate = sfloat(response[4:6])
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


@pytest.mark.virtual_only
@pytest.mark.tc("IDS/SEN/RCP/BV-07-C")
async def test_IDS_SEN_RCP_BV_07_C(pump, new_phone):
    """IDS.TS.p1 §4.6.2; IDS 1.0.1 §3.6.2.5. Total Daily Insulin reports the delivered bolus, basal and combined totals."""
    # setup: 4.2.2 preamble and a completed small bolus with the default zero basal profile
    phone = await paired_phone(pump, new_phone)
    reader = await phone.subscribe(IDD_STATUS_READER)
    await get_ready(pump, phone)
    await pump.command(f"ib bolus {SMALL_BOLUS_AMOUNT:g}", r"[Dd]ispatched")
    await _wait_for_completed_bolus(pump, SMALL_BOLUS_AMOUNT)
    # procedure
    response = await ask(reader, _op(GET_TOTAL_DAILY_INSULIN))
    # verdict
    _parse_total_daily_insulin(response, SMALL_BOLUS_AMOUNT)


async def test_total_daily_insulin_verdict_rejects_understated_total():
    bolus = bytes.fromhex("e8c3")  # 1000 x 10^-4 = 0.10 IU
    zero = le16(0)
    understated = bytes.fromhex("58c2")  # 600 x 10^-4 = 0.06 IU
    payload = _op(GET_TOTAL_DAILY_INSULIN_RESPONSE) + bolus + zero + understated
    with pytest.raises(AssertionError, match="Total daily insulin"):
        _parse_total_daily_insulin(payload, SMALL_BOLUS_AMOUNT)


async def test_total_daily_insulin_verdict_rejects_negative_basal():
    bolus = bytes.fromhex("e8c3")  # 1000 x 10^-4 = 0.10 IU
    negative = bytes.fromhex("18cc")  # -1000 x 10^-4 = -0.10 IU
    payload = _op(GET_TOTAL_DAILY_INSULIN_RESPONSE) + bolus + negative + bolus
    with pytest.raises(AssertionError, match="basal"):
        _parse_total_daily_insulin(payload, SMALL_BOLUS_AMOUNT)


@pytest.mark.virtual_only
@pytest.mark.tc("IDS/SEN/RCP/BV-09-C")
async def test_IDS_SEN_RCP_BV_09_C(pump, new_phone):
    """IDS.TS.p1 §4.6.3 Table 4.10; IDS 1.0.1 §3.6.2.7. Get Delivered Insulin returns two bounded FLOAT amounts."""
    # setup: 4.2.2 preamble and a completed small bolus with the default zero basal profile
    phone = await paired_phone(pump, new_phone)
    reader = await phone.subscribe(IDD_STATUS_READER)
    await get_ready(pump, phone)
    await pump.command(f"ib bolus {SMALL_BOLUS_AMOUNT:g}", r"[Dd]ispatched")
    await _wait_for_completed_bolus(pump, SMALL_BOLUS_AMOUNT)
    # procedure
    response = await ask(reader, _op(GET_DELIVERED_INSULIN))
    # verdict
    bolus, basal = _parse_delivered_insulin(response)
    assert bolus == pytest.approx(SMALL_BOLUS_AMOUNT, abs=0.01), (
        f"Delivered bolus insulin {bolus}, expected {SMALL_BOLUS_AMOUNT}"
    )
    assert basal == pytest.approx(0.0, abs=0.01), f"Delivered basal insulin {basal}, expected 0 with zero basal profile"


async def test_delivered_insulin_verdict_rejects_infinity():
    payload = _op(GET_DELIVERED_INSULIN_RESPONSE) + bytes.fromhex("feff7f00") + bytes(4)
    with pytest.raises(AssertionError, match="special value"):
        _parse_delivered_insulin(payload)


async def test_delivered_insulin_verdict_rejects_finite_out_of_range():
    out_of_range = ((0xFE << 24) | 8_000_001).to_bytes(4, "little")
    payload = _op(GET_DELIVERED_INSULIN_RESPONSE) + out_of_range + bytes(4)
    with pytest.raises(AssertionError, match=r"outside 0\.\.80,000 IU"):
        _parse_delivered_insulin(payload)


@pytest.mark.tc("IDS/SEN/RCPE/BI-01-C")
async def test_IDS_SEN_RCPE_BI_01_C(pump, new_phone):
    """IDS.TS.p1 §4.6.4 Table 4.11; IDS 1.0.1 §3.6.2.3. Get Active Bolus Delivery rejects an inactive bolus ID."""
    # setup: 4.2.2 preamble; find an inactive bolus ID from the active list
    phone = await paired_phone(pump, new_phone)
    reader = await phone.subscribe(IDD_STATUS_READER)
    active_ids = _active_bolus_ids(await ask(reader, _op(GET_ACTIVE_BOLUS_IDS)))
    inactive_id = 0xFFFF if 0xFFFF not in active_ids else 0xFFFE
    # procedure
    request = _op(GET_ACTIVE_BOLUS_DELIVERY) + le16(inactive_id) + bytes([PROGRAMMED])
    response = await ask(reader, request)
    # verdict
    expected = _response_code(GET_ACTIVE_BOLUS_DELIVERY, PROCEDURE_NOT_APPLICABLE)
    assert response == expected, f"Get Active Bolus Delivery response 0x{response.hex()}, expected 0x{expected.hex()}"


@pytest.mark.virtual_only
@pytest.mark.tc("IDS/SEN/RCPE/BI-02-C")
async def test_IDS_SEN_RCPE_BI_02_C(pump, new_phone):
    """IDS.TS.p1 §4.6.4; IDS 1.0.1 §3.6.2.3. Get Active Bolus Delivery rejects an RFU Bolus Value Selection."""
    # setup: 4.2.2 preamble and an active bolus ID acquired with Get Active Bolus IDs
    phone = await paired_phone(pump, new_phone)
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
    # setup: 4.2.2 preamble, record prior active template, STOP therapy, and clear active profile templates to 0
    phone = await paired_phone(pump, new_phone)
    reader = await phone.subscribe(IDD_STATUS_READER)
    command = await phone.subscribe(IDD_COMMAND)
    before = await ask(command, struct.pack("<H", 0x1248))
    original_active = before[3] if len(before) == 4 and before[:3] == struct.pack("<HB", 0x1274, 1) else None
    try:
        await pump.command("ib dispatch StopTherapy", r"Dispatched StopTherapy")
        await pump.command("ib dispatch ClearActiveBasalTemplate", r"Dispatched ClearActiveBasalTemplate")
        await wait_until(
            lambda: ask(command, struct.pack("<H", 0x1248)),
            struct.pack("<HB", 0x1274, 0),
            timeout=5,
        )
        # procedure: Get Active Basal Rate Delivery with no operand
        response = await ask(reader, _op(GET_ACTIVE_BASAL_RATE))
        # verdict
        expected = _response_code(GET_ACTIVE_BASAL_RATE, PROCEDURE_NOT_APPLICABLE)
        assert response == expected, f"Get Active Basal Rate response 0x{response.hex()}, expected 0x{expected.hex()}"
    finally:
        if original_active is not None:
            await ask(command, struct.pack("<HBB", 0x122E, 1, original_active))


@pytest.mark.tc("IDS/SEN/RCPE/BI-05-C")
async def test_IDS_SEN_RCPE_BI_05_C(pump, new_phone):
    """IDS.TS.p1 §4.6.4; IDS 1.0.1 §3.11.4. An RFU Status Reader CP Op Code returns Op Code not supported."""
    # setup: 4.2.2 preamble
    phone = await paired_phone(pump, new_phone)
    reader = await phone.subscribe(IDD_STATUS_READER)
    # procedure: Op Code from the RFU range
    opcode = 0x0505
    response = await ask(reader, _op(opcode))
    # verdict
    expected = _response_code(opcode, OP_CODE_NOT_SUPPORTED)
    assert response == expected, f"Status Reader CP response 0x{response.hex()}, expected 0x{expected.hex()}"
