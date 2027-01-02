"""Insulin Delivery Service Command Control Point conformance tests from IDS.TS.p1 §4.7."""

import asyncio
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
    IDD_ANNUNCIATION,
    IDD_COMMAND,
    IDD_COMMAND_DATA,
    IDD_FEATURES,
    IDD_STATUS,
    IDD_STATUS_CHANGED,
    IDD_STATUS_READER,
    INSULIN_DELIVERY_SERVICE,
)
from ble_common.steps import (
    RUN,
    STOP,
    alarm_id,
    clear_alarms,
    get_ready,
    le16,
    paired_phone,
    raise_alarm,
    read_therapy,
    sfloat,
    units,
    wait_until,
)

pytestmark = pytest.mark.asyncio

RESPONSE_CODE = 0x0F55
SET_THERAPY_CONTROL_STATE = 0x0F5A
SET_FLIGHT_MODE = 0x0F66
SNOOZE_ANNUNCIATION = 0x0F69
SNOOZE_ANNUNCIATION_RESPONSE = 0x0F96
CONFIRM_ANNUNCIATION = 0x0F99
CONFIRM_ANNUNCIATION_RESPONSE = 0x0FA5
READ_BASAL_PROFILE = 0x0FAA
READ_BASAL_PROFILE_RESPONSE = 0x0FC3
WRITE_BASAL_PROFILE = 0x0FCC
WRITE_BASAL_PROFILE_RESPONSE = 0x0FF0
SET_TBR = 0x0FFF
CANCEL_TBR = 0x1111
SET_BOLUS = 0x114B
SET_BOLUS_RESPONSE = 0x1177
CANCEL_BOLUS = 0x1178
CANCEL_BOLUS_RESPONSE = 0x1187
GET_AVAILABLE_BOLUSES = 0x1188
GET_AVAILABLE_BOLUSES_RESPONSE = 0x11B4
GET_TEMPLATE_STATUS = 0x11EE
GET_TEMPLATE_STATUS_RESPONSE = 0x1212
RESET_TEMPLATE_STATUS = 0x121D
RESET_TEMPLATE_STATUS_RESPONSE = 0x1221
ACTIVATE_PROFILE_TEMPLATES = 0x122E
ACTIVATE_PROFILE_TEMPLATES_RESPONSE = 0x1247
GET_ACTIVATED_PROFILE_TEMPLATES = 0x1248
GET_ACTIVATED_PROFILE_TEMPLATES_RESPONSE = 0x1274

SUCCESS = 0x0F
OP_CODE_NOT_SUPPORTED = 0x70
INVALID_OPERAND = 0x71
PARAMETER_OUT_OF_RANGE = 0x73
PROCEDURE_NOT_APPLICABLE = 0x74
PLAUSIBILITY_CHECK_FAILED = 0x75
MAXIMUM_BOLUS_NUMBER_REACHED = 0x76

STATUS_READER_RESPONSE = 0x0303
RESET_STATUS = 0x030C
GET_ACTIVE_BOLUS_DELIVERY = 0x0356
GET_ACTIVE_BASAL_RATE = 0x0365
GET_ACTIVE_BASAL_RATE_RESPONSE = 0x036A

RUN_THERAPY = bytes.fromhex("5A0F 55")
PROGRAMMED = 0x0F
FAST_BOLUS = 0x33
ABSOLUTE_TBR = 0x33
COMMANDED_BOLUS = 0x5A
BASAL_PROFILE_TYPE = 0x33
OCCLUSION = 0x003C
ANNUNCIATION_STATUS_CHANGED = 0x0008
ANNUNCIATION_PRESENT = 0x01
PENDING = 0x33
SNOOZED = 0x3C
SFLOAT_NAN = 0x07FF
OPERATIONAL_STATES = {0x0F, 0x33, 0x3C, 0x55, 0x5A, 0x66, 0x96}
BOLUS_AMOUNT = 5.0
TBR_RATE = 0.5
TBR_MINUTES = 30
TEMPLATE_MAX_BLOCKS = 24
SNOOZE_SECONDS = 120
SNOOZE_ROUNDING_ALLOWANCE = 1.5
SNOOZE_WAIT_SECONDS = 130
BV01_ORDER_ERROR = "IDD Command Control Point Success response arrived before IDD Status Run indication"
PROFILE = [(180, 1.0), (330, 1.5), (345, 2.0), (345, 0.5), (240, 1.0)]
ALT_PROFILE = [(360, 0.75), (360, 1.25), (360, 0.5), (360, 1.0)]


def _op(code):
    return struct.pack("<H", code)


def _response_code(request_opcode, code):
    return _op(RESPONSE_CODE) + _op(request_opcode) + bytes([code])


def _status_reader_response_code(request_opcode, code):
    return _op(STATUS_READER_RESPONSE) + _op(request_opcode) + bytes([code])


def _drain(channel):
    while not channel.events.empty():
        channel.events.get_nowait()


def _valid_id_status(value, expected_state, label):
    assert len(value) == 5, f"{label} is {len(value)} octets, expected 5"
    assert value[0] == expected_state, (
        f"{label} therapy state 0x{value[0]:02x}, expected 0x{expected_state:02x}"
    )
    assert value[1] in OPERATIONAL_STATES, f"{label} operational state 0x{value[1]:02x} is invalid"
    if int.from_bytes(value[2:4], "little") != SFLOAT_NAN:
        assert sfloat(value[2:4]) >= 0, f"{label} reservoir amount is negative"
    assert value[4] & ~0x01 == 0, f"{label} Flags 0x{value[4]:02x} has RFU bits set"


def _verify_bv01_exchange(events, final_status, status_handle, command_handle):
    assert len(events) == 2 and all(event is not None for event in events), (
        f"expected IDD Status indication and Command CP response, got {events!r}"
    )
    for kind, handle, value in events:
        assert kind == "indication", (
            f"expected IDD Status and Command CP indications, got {kind} "
            f"on handle 0x{handle:04x} value 0x{value.hex()}"
        )
    status_events = [event for event in events if event[1] == status_handle]
    response_events = [event for event in events if event[1] == command_handle]
    assert len(status_events) == 1 and len(response_events) == 1, (
        f"expected one IDD Status indication and one Command CP response, got handles "
        f"{[f'0x{event[1]:04x}' for event in events]}"
    )
    status_value = status_events[0][2]
    response_value = response_events[0][2]
    _valid_id_status(status_value, RUN, "IDD Status indication")
    expected_response = _response_code(SET_THERAPY_CONTROL_STATE, SUCCESS)
    assert response_value == expected_response, (
        f"Set Therapy Control State response 0x{response_value.hex()}, "
        f"expected 0x{expected_response.hex()}"
    )
    _valid_id_status(final_status, RUN, "IDD Status read")
    assert events[0][1] == status_handle, (
        f"{BV01_ORDER_ERROR}: got Command CP response 0x{response_value.hex()} before "
        f"IDD Status 0x{status_value.hex()}"
    )


def _verify_snooze_pending(sent_at, received_at, kind, handle, value, *, annunciation_handle, instance_id):
    elapsed = received_at - sent_at
    minimum = SNOOZE_SECONDS - SNOOZE_ROUNDING_ALLOWANCE
    assert elapsed >= minimum, (
        f"IDD Annunciation Status Pending indication arrived after {elapsed:.3f} s, "
        f"expected at least {minimum:g} s for the {SNOOZE_SECONDS} s snooze period"
    )
    assert kind == "indication" and handle == annunciation_handle, (
        f"expected IDD Annunciation Status Pending indication after snooze time, got {kind} "
        f"on handle 0x{handle:04x} value 0x{value.hex()}"
    )
    assert len(value) == 6 and value[0] & ANNUNCIATION_PRESENT, (
        f"IDD Annunciation Status Pending indication 0x{value.hex()}, expected active annunciation"
    )
    assert alarm_id(value) == instance_id and int.from_bytes(value[3:5], "little") == OCCLUSION, (
        f"IDD Annunciation Status Pending record 0x{value.hex()} does not identify the snoozed annunciation"
    )
    assert value[5] == PENDING, (
        f"IDD Annunciation Status 0x{value[5]:02x}, expected Pending 0x{PENDING:02x}"
    )


async def _preamble(pump, new_phone, *, status_reader=False):
    phone = await paired_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    command = await find_single_characteristic(channel, INSULIN_DELIVERY_SERVICE, IDD_COMMAND)
    disabled, enabled = await configure_cccd(channel, command, b"\x02\x00")
    assert disabled == b"\x00\x00", f"Command CP disabled CCCD 0x{disabled.hex()}, expected 0x0000"
    assert enabled == b"\x02\x00", f"Command CP enabled CCCD 0x{enabled.hex()}, expected 0x0200"
    data = await find_single_characteristic(channel, INSULIN_DELIVERY_SERVICE, IDD_COMMAND_DATA)
    disabled, enabled = await configure_cccd(channel, data, b"\x01\x00")
    assert disabled == b"\x00\x00", f"Command Data disabled CCCD 0x{disabled.hex()}, expected 0x0000"
    assert enabled == b"\x01\x00", f"Command Data enabled CCCD 0x{enabled.hex()}, expected 0x0100"
    reader = None
    if status_reader:
        reader = await find_single_characteristic(channel, INSULIN_DELIVERY_SERVICE, IDD_STATUS_READER)
        disabled, enabled = await configure_cccd(channel, reader, b"\x02\x00")
        assert disabled == b"\x00\x00", f"Status Reader CP disabled CCCD 0x{disabled.hex()}, expected 0x0000"
        assert enabled == b"\x02\x00", f"Status Reader CP enabled CCCD 0x{enabled.hex()}, expected 0x0200"
    return phone, channel, command, data, reader


async def _expect_event(channel, kind, handle, expected=None, message="event"):
    got_kind, got_handle, value = await channel.next_event()
    assert got_kind == kind, (
        f"{message}: got {got_kind} on handle 0x{got_handle:04x} value 0x{value.hex()}, expected {kind}"
    )
    assert got_handle == handle, (
        f"{message}: handle 0x{got_handle:04x} value 0x{value.hex()}, expected handle 0x{handle:04x}"
    )
    if expected is not None:
        assert value == expected, f"{message}: value 0x{value.hex()}, expected 0x{expected.hex()}"
    return value


async def _expect_indication(channel, handle, expected=None, message="indication"):
    return await _expect_event(channel, "indication", handle, expected, message)


async def _send_command(channel, command, request):
    await write_characteristic_value(channel, command.declaration.value_handle, request)


async def _send_response_command(channel, command, request, expected_response, message):
    await _send_command(channel, command, request)
    return await _expect_indication(channel, command.declaration.value_handle, expected_response, message)


def _parse_template_status(record):
    assert len(record) >= 4, f"Template Status record is too short: 0x{record.hex()}"
    template_type, starting_number, count, max_blocks = record[:4]
    flags_bytes = record[4:]
    expected_length = (2 * count + 7) // 8
    assert len(flags_bytes) == expected_length, (
        f"Template Status record has {len(record)} octets, expected {4 + expected_length} for {count} templates"
    )
    flags_value = int.from_bytes(flags_bytes, "little")
    assert flags_value >> (2 * count) == 0, "Template Status padding bits are not zero"
    templates = [
        {
            "configurable": bool((flags_value >> (2 * index)) & 0x01),
            "configured": bool((flags_value >> (2 * index + 1)) & 0x01),
        }
        for index in range(count)
    ]
    return {
        "type": template_type,
        "starting_number": starting_number,
        "count": count,
        "max_blocks": max_blocks,
        "templates": templates,
    }


async def _get_template_status(channel, command, data):
    _drain(channel)
    await _send_command(channel, command, _op(GET_TEMPLATE_STATUS))
    records = []
    while True:
        kind, handle, value = await channel.next_event()
        if kind == "indication":
            expected = _response_code(GET_TEMPLATE_STATUS, SUCCESS)
            assert handle == command.declaration.value_handle, (
                f"Template Status indication handle 0x{handle:04x}, "
                f"expected 0x{command.declaration.value_handle:04x}"
            )
            assert value == expected, (
                f"Template Status response 0x{value.hex()}, expected 0x{expected.hex()}"
            )
            break
        assert kind == "notification", f"Template Status got {kind} on handle 0x{handle:04x}"
        assert handle == data.declaration.value_handle, (
            f"Template Status notification handle 0x{handle:04x}, "
            f"expected 0x{data.declaration.value_handle:04x}"
        )
        assert value[:2] == _op(GET_TEMPLATE_STATUS_RESPONSE), (
            f"Template Status notification opcode 0x{value[:2].hex()}, "
            f"expected 0x{_op(GET_TEMPLATE_STATUS_RESPONSE).hex()}"
        )
        records.append(_parse_template_status(value[2:]))
    return records


def _template_number(records, template_type=BASAL_PROFILE_TYPE):
    matches = [record for record in records if record["type"] == template_type]
    assert len(matches) == 1, f"expected one template type 0x{template_type:02x} record, found {len(matches)}"
    record = matches[0]
    assert record["count"] >= 1, "Template Status record has no templates"
    return record["starting_number"]


def _profile_record_raw(raw_blocks, first_index, *, last, template=1):
    flags = (1 if last else 0) | (2 if len(raw_blocks) > 1 else 0) | (4 if len(raw_blocks) > 2 else 0)
    payload = b"".join(le16(minutes) + rate_bytes for minutes, rate_bytes in raw_blocks)
    return _op(WRITE_BASAL_PROFILE) + bytes([flags, template, first_index]) + payload


def _profile_record(blocks, first_index, *, last, template=1):
    raw_blocks = [(minutes, units(rate)) for minutes, rate in blocks]
    return _profile_record_raw(raw_blocks, first_index, last=last, template=template)


async def _write_profile_raw(channel, command, raw_blocks, template=1):
    chunks = [raw_blocks[i : i + 3] for i in range(0, len(raw_blocks), 3)]
    responses = []
    for index, chunk in enumerate(chunks):
        first_index = index * 3 + 1
        last = index == len(chunks) - 1
        request = _profile_record_raw(chunk, first_index, last=last, template=template)
        await _send_command(channel, command, request)
        expected = _op(WRITE_BASAL_PROFILE_RESPONSE) + bytes([1 if last else 0, template, first_index])
        responses.append(
            await _expect_indication(
                channel,
                command.declaration.value_handle,
                expected,
                f"Write Basal Profile chunk {first_index}",
            )
        )
    return responses


async def _write_profile(channel, command, blocks, template=1):
    raw_blocks = [(minutes, units(rate)) for minutes, rate in blocks]
    return await _write_profile_raw(channel, command, raw_blocks, template)


async def _read_profile_raw(channel, command, data, template_number):
    await _send_command(channel, command, _op(READ_BASAL_PROFILE) + bytes([template_number]))
    raw_blocks = []
    blocks = []
    notifications = 0
    while True:
        kind, handle, value = await channel.next_event()
        if kind == "indication":
            expected = _response_code(READ_BASAL_PROFILE, SUCCESS)
            assert handle == command.declaration.value_handle, (
                f"Read Basal Profile indication handle 0x{handle:04x}, "
                f"expected 0x{command.declaration.value_handle:04x}"
            )
            assert value == expected, f"Read Basal Profile response 0x{value.hex()}, expected 0x{expected.hex()}"
            break
        assert kind == "notification", f"Read Basal Profile got {kind} on handle 0x{handle:04x}"
        assert handle == data.declaration.value_handle, (
            f"Read Basal Profile notification handle 0x{handle:04x}, "
            f"expected 0x{data.declaration.value_handle:04x}"
        )
        assert value[:2] == _op(READ_BASAL_PROFILE_RESPONSE), (
            f"Read Basal Profile notification opcode 0x{value[:2].hex()}, "
            f"expected 0x{_op(READ_BASAL_PROFILE_RESPONSE).hex()}"
        )
        flags = value[2]
        assert flags & ~0x03 == 0, f"Read Basal Profile record Flags 0x{flags:02x} has RFU bits set"
        assert (flags & 0x02) == 0 or (flags & 0x01), (
            f"Read Basal Profile record Flags 0x{flags:02x} has a third block without a second block"
        )
        record_template = value[3]
        first_index = value[4]
        count = 1 + bool(flags & 0x01) + bool(flags & 0x02)
        assert record_template == template_number, (
            f"Read Basal Profile record template {record_template}, expected {template_number}"
        )
        assert first_index == len(blocks) + 1, (
            f"Read Basal Profile record first index {first_index}, expected {len(blocks) + 1}"
        )
        assert len(value) == 5 + 4 * count, (
            f"Read Basal Profile record is {len(value)} octets, expected {5 + 4 * count}"
        )
        offset = 5
        for _ in range(count):
            minutes = int.from_bytes(value[offset : offset + 2], "little")
            rate_bytes = value[offset + 2 : offset + 4]
            raw_blocks.append((minutes, rate_bytes))
            blocks.append((minutes, round(sfloat(rate_bytes), 2)))
            offset += 4
        notifications += 1
    return raw_blocks, blocks, notifications


async def _read_profile(channel, command, data, template_number):
    _, blocks, notifications = await _read_profile_raw(channel, command, data, template_number)
    return blocks, notifications


async def _restore_profile(channel, command, data, template_number, raw_blocks, expected_blocks):
    _drain(channel)
    await _get_template_status(channel, command, data)
    await _write_profile_raw(channel, command, raw_blocks, template_number)
    restored_raw, restored, _ = await _read_profile_raw(channel, command, data, template_number)
    assert restored == expected_blocks, f"restored basal profile readback {restored}, expected {expected_blocks}"
    assert restored_raw == raw_blocks, (
        f"restored basal profile raw blocks {restored_raw}, expected {raw_blocks}"
    )


async def _clear_status_flag(channel, reader, flags):
    _drain(channel)
    request = _op(RESET_STATUS) + le16(flags)
    expected = _status_reader_response_code(RESET_STATUS, SUCCESS)
    await _send_response_command(channel, reader, request, expected, "Reset Status")


async def _active_annunciation_id(channel, annunciation):
    value = await read_attribute(channel, annunciation.declaration.value_handle)
    assert len(value) == 6 and value[0] & ANNUNCIATION_PRESENT, (
        f"IDD Annunciation Status 0x{value.hex()} has no active annunciation"
    )
    return alarm_id(value), value


async def _snooze_alarm(channel, command, instance_id):
    _drain(channel)
    request = _op(SNOOZE_ANNUNCIATION) + le16(instance_id)
    expected = _op(SNOOZE_ANNUNCIATION_RESPONSE) + le16(instance_id)
    await _send_command(channel, command, request)
    while True:
        kind, handle, value = await channel.next_event()
        if kind == "indication" and handle == command.declaration.value_handle:
            assert value == expected, f"Snooze Annunciation response 0x{value.hex()}, expected 0x{expected.hex()}"
            return
        assert kind == "indication" and handle != command.declaration.value_handle, (
            f"Snooze Annunciation unexpected {kind} on handle 0x{handle:04x}: 0x{value.hex()}"
        )


async def _set_tbr_command(channel, command, rate=0.5, minutes=30):
    request = _op(SET_TBR) + bytes([0, ABSOLUTE_TBR]) + units(rate) + le16(minutes)
    await _send_response_command(
        channel,
        command,
        request,
        _response_code(SET_TBR, SUCCESS),
        "Set TBR Adjustment",
    )
    return request


async def _raw_status_reader(channel, reader, request):
    _drain(channel)
    await _send_command(channel, reader, request)
    kind, handle, value = await channel.next_event()
    assert kind == "indication" and handle == reader.declaration.value_handle, (
        f"Status Reader CP unexpected {kind} on handle 0x{handle:04x}: 0x{value.hex()}"
    )
    return value


def _parse_active_basal_rate(response):
    assert response[:2] == _op(GET_ACTIVE_BASAL_RATE_RESPONSE), (
        f"Get Active Basal Rate Delivery response 0x{response.hex()}, "
        f"expected opcode 0x{GET_ACTIVE_BASAL_RATE_RESPONSE:04x}"
    )
    assert len(response) >= 6, f"Get Active Basal Rate Delivery response is too short: 0x{response.hex()}"
    flags = response[2]
    assert flags & ~0x07 == 0, f"Active Basal Rate Delivery Flags 0x{flags:02x} has RFU bits set"
    result = {
        "flags": flags,
        "template": response[3],
        "scheduled_rate": sfloat(response[4:6]),
    }
    offset = 6
    if flags & 0x01:
        assert len(response) >= offset + 7, "TBR fields are missing from the response"
        result["tbr_type"] = response[offset]
        result["tbr_rate"] = sfloat(response[offset + 1 : offset + 3])
        result["tbr_duration"] = int.from_bytes(response[offset + 3 : offset + 5], "little")
        result["tbr_remaining"] = int.from_bytes(response[offset + 5 : offset + 7], "little")
        offset += 7
    if flags & 0x02:
        assert flags & 0x01, "TBR Template Number is present without TBR Present"
        assert len(response) >= offset + 1, "TBR Template Number is missing from the response"
        result["tbr_template"] = response[offset]
        offset += 1
    if flags & 0x04:
        assert len(response) >= offset + 1, "Basal Delivery Context is missing from the response"
        result["context"] = response[offset]
        offset += 1
    assert len(response) == offset, (
        f"Get Active Basal Rate Delivery response has {len(response)} octets, expected {offset}"
    )
    return result


def _set_bolus_command(amount):
    return (
        _op(SET_BOLUS)
        + bytes([0x04, FAST_BOLUS])
        + units(amount)
        + units(0)
        + le16(0)
        + bytes([COMMANDED_BOLUS])
    )


async def _start_bolus_command(channel, command, amount=BOLUS_AMOUNT):
    _drain(channel)
    request = _set_bolus_command(amount)
    await _send_command(channel, command, request)
    kind, handle, value = await channel.next_event()
    assert kind == "indication" and handle == command.declaration.value_handle, (
        f"Set Bolus unexpected {kind} on handle 0x{handle:04x}: 0x{value.hex()}"
    )
    assert value[:2] == _op(SET_BOLUS_RESPONSE), (
        f"Set Bolus response 0x{value.hex()}, expected Set Bolus Response 0x{SET_BOLUS_RESPONSE:04x}"
    )
    assert len(value) == 4, f"Set Bolus Response is {len(value)} octets, expected 4"
    bolus_id = int.from_bytes(value[2:4], "little")
    assert bolus_id != 0, "Set Bolus Response has Bolus ID 0"
    return bolus_id


async def _cancel_bolus_shell(pump, bolus_id):
    await pump.command(f"ib dispatch CancelBolus {bolus_id}", r"Dispatched CancelBolus")


async def _active_bolus_delivery_response(channel, reader, bolus_id):
    _drain(channel)
    request = _op(GET_ACTIVE_BOLUS_DELIVERY) + le16(bolus_id) + bytes([PROGRAMMED])
    await _send_command(channel, reader, request)
    kind, handle, value = await channel.next_event()
    assert kind == "indication" and handle == reader.declaration.value_handle, (
        f"Get Active Bolus Delivery unexpected {kind} on handle 0x{handle:04x}: 0x{value.hex()}"
    )
    return value


@pytest.mark.virtual_only
@pytest.mark.tc("IDS/SEN/CCP/BV-01-C")
async def test_IDS_SEN_CCP_BV_01_C(pump, new_phone):
    """IDS.TS.p1 §4.7; IDS 1.0.1 §3.7.2.2. Run indication precedes the Set Therapy Control State response."""
    # setup: preamble, Status indication configured, IUT stopped and ready to run
    phone, channel, command, _, _ = await _preamble(pump, new_phone)
    status = await find_single_characteristic(channel, INSULIN_DELIVERY_SERVICE, IDD_STATUS)
    await configure_cccd(channel, status, b"\x02\x00")
    await get_ready(pump, phone)
    # setup: transition to Stop through the command; ignore the Status indication until the CP response
    await _send_command(channel, command, bytes.fromhex("5A0F 33"))
    while True:
        kind, handle, value = await channel.next_event()
        if kind == "indication" and handle == command.declaration.value_handle:
            expected_stop = _response_code(SET_THERAPY_CONTROL_STATE, SUCCESS)
            assert value == expected_stop, (
                f"Set Stop response 0x{value.hex()}, expected 0x{expected_stop.hex()}"
            )
            break
    await wait_until(lambda: read_therapy(phone), STOP)
    value = await read_attribute(channel, status.declaration.value_handle)
    assert value[0] == STOP, f"IDD Status therapy state 0x{value[0]:02x}, expected Stop 0x33"
    _drain(channel)
    # procedure: write Run, capture the two indications and read the final Status value
    await _send_command(channel, command, RUN_THERAPY)
    events = []
    for _ in range(2):
        try:
            events.append(await channel.next_event())
        except TimeoutError:
            events.append(None)
    final_status = await read_attribute(channel, status.declaration.value_handle)
    _verify_bv01_exchange(
        events,
        final_status,
        status.declaration.value_handle,
        command.declaration.value_handle,
    )


@pytest.mark.tc("IDS/SEN/CCP/BV-02-C")
async def test_IDS_SEN_CCP_BV_02_C(pump, new_phone):
    """IDS.TS.p1 §4.7; IDS 1.0.1 §3.7.2.3. Set Flight Mode is confirmed with Success before activation."""
    # setup: preamble
    phone, channel, command, _, _ = await _preamble(pump, new_phone)
    # procedure: write Set Flight Mode with no operand
    _drain(channel)
    try:
        await _send_command(channel, command, _op(SET_FLIGHT_MODE))
        response = await _expect_indication(
            channel,
            command.declaration.value_handle,
            message="Set Flight Mode response",
        )
        # verdict: Success indication precedes radio shutoff
        expected = _response_code(SET_FLIGHT_MODE, SUCCESS)
        assert response == expected, (
            f"Set Flight Mode response 0x{response.hex()}, expected Success before activation 0x{expected.hex()}"
        )
        assert await phone.wait_disconnected(timeout=5.0), "Pump did not disconnect after Set Flight Mode"
        await pump.command("ib bt flight status", r"Flight mode: on")
    finally:
        await pump.command("ib bt flight off", r"Flight mode disabled: BLE ready")
        await pump.command("ib bt flight status", r"Flight mode: off")


@pytest.mark.tc("IDS/SEN/CCP/BV-03-C")
async def test_IDS_SEN_CCP_BV_03_C(pump, new_phone):
    """IDS.TS.p1 §4.7; IDS 1.0.1 §3.7.2.4. Snoozed indication precedes the response and Pending follows expiry."""
    # setup: annunciation, known instance ID, cleared flag, preamble and indications
    phone, channel, command, _, reader = await _preamble(pump, new_phone, status_reader=True)
    annunciation = await find_single_characteristic(channel, INSULIN_DELIVERY_SERVICE, IDD_ANNUNCIATION)
    status_changed = await find_single_characteristic(channel, INSULIN_DELIVERY_SERVICE, IDD_STATUS_CHANGED)
    await configure_cccd(channel, annunciation, b"\x02\x00")
    await raise_alarm(pump, OCCLUSION)
    try:
        instance_id, initial = await _active_annunciation_id(channel, annunciation)
        await _clear_status_flag(channel, reader, ANNUNCIATION_STATUS_CHANGED)
        flags = int.from_bytes(await read_attribute(channel, status_changed.declaration.value_handle), "little")
        assert flags & ANNUNCIATION_STATUS_CHANGED == 0, (
            f"IDD Status Changed Flags 0x{flags:04x} still has Annunciation Status Changed set"
        )
        _drain(channel)
        # procedure: snooze the annunciation, timestamping from the write and on Pending receipt
        snooze_sent_at = asyncio.get_running_loop().time()
        await _send_command(channel, command, _op(SNOOZE_ANNUNCIATION) + le16(instance_id))
        kind, handle, value = await channel.next_event()
        assert kind == "indication" and handle == annunciation.declaration.value_handle, (
            f"expected IDD Annunciation Status indication before the Command CP response, got {kind} "
            f"on handle 0x{handle:04x} value 0x{value.hex()}"
        )
        assert len(value) == 6 and value[0] & ANNUNCIATION_PRESENT, (
            f"IDD Annunciation Status indication 0x{value.hex()}, expected an active annunciation"
        )
        assert alarm_id(value) == instance_id, (
            f"IDD Annunciation Status Instance ID {alarm_id(value)}, expected {instance_id}"
        )
        assert int.from_bytes(value[3:5], "little") == OCCLUSION, (
            f"IDD Annunciation Status type 0x{int.from_bytes(value[3:5], 'little'):04x}, expected 0x{OCCLUSION:04x}"
        )
        assert value[5] == SNOOZED, (
            f"IDD Annunciation Status 0x{value[5]:02x}, expected Snoozed 0x{SNOOZED:02x}"
        )
        response = await _expect_indication(
            channel,
            command.declaration.value_handle,
            _op(SNOOZE_ANNUNCIATION_RESPONSE) + le16(instance_id),
            "Snooze Annunciation response",
        )
        assert response == _op(SNOOZE_ANNUNCIATION_RESPONSE) + le16(instance_id)
        # flag is set for the snooze change
        flags = int.from_bytes(await read_attribute(channel, status_changed.declaration.value_handle), "little")
        assert flags & ANNUNCIATION_STATUS_CHANGED, (
            f"IDD Status Changed Flags 0x{flags:04x} is missing Annunciation Status Changed"
        )
        # after snooze time, Pending indication no earlier than the configured snooze period
        pending_received_at, kind, handle, value = await channel.next_event_timed(timeout=SNOOZE_WAIT_SECONDS)
        _verify_snooze_pending(
            snooze_sent_at,
            pending_received_at,
            kind,
            handle,
            value,
            annunciation_handle=annunciation.declaration.value_handle,
            instance_id=instance_id,
        )
        # verdict
        assert initial[5] == PENDING, (
            f"IDD Annunciation Status before snooze 0x{initial[5]:02x}, expected Pending 0x{PENDING:02x}"
        )
    finally:
        await clear_alarms(pump, OCCLUSION)


async def _prepare_snoozed_annunciation(pump, channel, command, reader, annunciation, status_changed):
    await raise_alarm(pump, OCCLUSION)
    instance_id, _ = await _active_annunciation_id(channel, annunciation)
    await _snooze_alarm(channel, command, instance_id)
    value = await read_attribute(channel, annunciation.declaration.value_handle)
    assert len(value) == 6 and value[5] == SNOOZED, (
        f"Snoozed annunciation read 0x{value.hex()}, expected status Snoozed 0x{SNOOZED:02x}"
    )
    await _clear_status_flag(channel, reader, ANNUNCIATION_STATUS_CHANGED)
    flags = int.from_bytes(await read_attribute(channel, status_changed.declaration.value_handle), "little")
    assert flags & ANNUNCIATION_STATUS_CHANGED == 0, (
        f"IDD Status Changed Flags 0x{flags:04x} still has Annunciation Status Changed set"
    )
    _drain(channel)
    return instance_id


@pytest.mark.tc("IDS/SEN/CCP/BV-04-C")
async def test_IDS_SEN_CCP_BV_04_C(pump, new_phone):
    """IDS.TS.p1 §4.7.1 Table 4.12; IDS 1.0.1 §3.7.2.5. Confirm a snoozed annunciation by instance ID."""
    # setup: snoozed annunciation with known instance ID and cleared Status Changed flag
    phone, channel, command, _, reader = await _preamble(pump, new_phone, status_reader=True)
    annunciation = await find_single_characteristic(channel, INSULIN_DELIVERY_SERVICE, IDD_ANNUNCIATION)
    status_changed = await find_single_characteristic(channel, INSULIN_DELIVERY_SERVICE, IDD_STATUS_CHANGED)
    try:
        instance_id = await _prepare_snoozed_annunciation(
            pump, channel, command, reader, annunciation, status_changed
        )
        # procedure
        request = _op(CONFIRM_ANNUNCIATION) + le16(instance_id)
        expected = _op(CONFIRM_ANNUNCIATION_RESPONSE) + le16(instance_id)
        await _send_response_command(channel, command, request, expected, "Confirm Annunciation response")
        # verdict: flag set and annunciation no longer present
        flags = int.from_bytes(await read_attribute(channel, status_changed.declaration.value_handle), "little")
        assert flags & ANNUNCIATION_STATUS_CHANGED, (
            f"IDD Status Changed Flags 0x{flags:04x} is missing Annunciation Status Changed"
        )
        value = await read_attribute(channel, annunciation.declaration.value_handle)
        assert value[0] & ANNUNCIATION_PRESENT == 0, (
            f"IDD Annunciation Status Flags 0x{value[0]:02x} still has Annunciation Present set"
        )
    finally:
        await clear_alarms(pump, OCCLUSION)


@pytest.mark.tc("IDS/SEN/CCP/BV-05-C")
async def test_IDS_SEN_CCP_BV_05_C(pump, new_phone):
    """IDS.TS.p1 §4.7.1 Table 4.12; IDS 1.0.1 §3.7.2.5. Confirm a pending annunciation by instance ID."""
    # setup: pending annunciation with known instance ID and cleared Status Changed flag
    phone, channel, command, _, reader = await _preamble(pump, new_phone, status_reader=True)
    annunciation = await find_single_characteristic(channel, INSULIN_DELIVERY_SERVICE, IDD_ANNUNCIATION)
    status_changed = await find_single_characteristic(channel, INSULIN_DELIVERY_SERVICE, IDD_STATUS_CHANGED)
    await raise_alarm(pump, OCCLUSION)
    try:
        instance_id, initial = await _active_annunciation_id(channel, annunciation)
        assert initial[5] == PENDING, (
            f"IDD Annunciation Status 0x{initial[5]:02x}, expected Pending 0x{PENDING:02x}"
        )
        await _clear_status_flag(channel, reader, ANNUNCIATION_STATUS_CHANGED)
        flags = int.from_bytes(await read_attribute(channel, status_changed.declaration.value_handle), "little")
        assert flags & ANNUNCIATION_STATUS_CHANGED == 0, (
            f"IDD Status Changed Flags 0x{flags:04x} still has Annunciation Status Changed set"
        )
        _drain(channel)
        # procedure
        request = _op(CONFIRM_ANNUNCIATION) + le16(instance_id)
        expected = _op(CONFIRM_ANNUNCIATION_RESPONSE) + le16(instance_id)
        await _send_response_command(channel, command, request, expected, "Confirm Annunciation response")
        # verdict
        flags = int.from_bytes(await read_attribute(channel, status_changed.declaration.value_handle), "little")
        assert flags & ANNUNCIATION_STATUS_CHANGED, (
            f"IDD Status Changed Flags 0x{flags:04x} is missing Annunciation Status Changed"
        )
        value = await read_attribute(channel, annunciation.declaration.value_handle)
        assert value[0] & ANNUNCIATION_PRESENT == 0, (
            f"IDD Annunciation Status Flags 0x{value[0]:02x} still has Annunciation Present set"
        )
    finally:
        await clear_alarms(pump, OCCLUSION)


@pytest.mark.tc("IDS/SEN/CCP/BV-06-C")
async def test_IDS_SEN_CCP_BV_06_C(pump, new_phone):
    """IDS.TS.p1 §4.7.2 Table 4.13; IDS 1.0.1 §3.7.2.6. Read the configured basal profile in Command Data records."""
    # setup: preamble, configured template number and a known multi-block profile written in setup
    _, channel, command, data, _ = await _preamble(pump, new_phone)
    records = await _get_template_status(channel, command, data)
    template_number = _template_number(records)
    assert records[0]["templates"][0]["configured"], "basal profile template is not configured"
    original_raw, original, _ = await _read_profile_raw(channel, command, data, template_number)
    target = PROFILE if original != PROFILE else ALT_PROFILE
    _drain(channel)
    try:
        await _write_profile(channel, command, target, template_number)
        _drain(channel)
        # procedure: write Read Basal Rate Profile Template
        blocks, notification_count = await _read_profile(channel, command, data, template_number)
        # verdict: at least two records and exact known profile content
        assert notification_count >= 2, (
            f"Read Basal Rate Profile sent {notification_count} record(s), expected multiple for {len(target)} blocks"
        )
        assert blocks == target, f"Read Basal Rate Profile blocks {blocks}, expected {target}"
    finally:
        await _restore_profile(channel, command, data, template_number, original_raw, original)


@pytest.mark.tc("IDS/SEN/CCP/BV-10-C")
async def test_IDS_SEN_CCP_BV_10_C(pump, new_phone):
    """IDS.TS.p1 §4.7.3 Table 4.14; IDS 1.0.1 §3.7.2.7. Write a complete basal profile and verify it is stored."""
    # setup: preamble, template details and existing profile
    _, channel, command, data, _ = await _preamble(pump, new_phone)
    records = await _get_template_status(channel, command, data)
    template_number = _template_number(records)
    assert records[0]["templates"][0]["configurable"], "basal profile template is not configurable"
    original_raw, original, _ = await _read_profile_raw(channel, command, data, template_number)
    target = PROFILE if original != PROFILE else ALT_PROFILE
    assert target != original, "Write Basal Profile test profile must differ from the stored profile"
    _drain(channel)
    try:
        # procedure: separate non-final and final records for a changed profile
        first_chunk = target[:3]
        final_chunk = target[3:]
        await _send_command(channel, command, _profile_record(first_chunk, 1, last=False))
        await _expect_indication(
            channel,
            command.declaration.value_handle,
            _op(WRITE_BASAL_PROFILE_RESPONSE) + bytes([0, template_number, 1]),
            "Write Basal Profile non-final response",
        )
        await _send_command(channel, command, _profile_record(final_chunk, 4, last=True))
        await _expect_indication(
            channel,
            command.declaration.value_handle,
            _op(WRITE_BASAL_PROFILE_RESPONSE) + bytes([1, template_number, 4]),
            "Write Basal Profile final response",
        )
        # verdict: template configured and changed stored values readable
        records = await _get_template_status(channel, command, data)
        assert records[0]["templates"][0]["configured"], "basal profile template is not configured after write"
        blocks, _ = await _read_profile(channel, command, data, template_number)
        assert blocks == target, f"stored basal profile blocks {blocks}, expected {target}"
    finally:
        await _restore_profile(channel, command, data, template_number, original_raw, original)


@pytest.mark.virtual_only
@pytest.mark.tc("IDS/SEN/CCP/BV-14-C")
async def test_IDS_SEN_CCP_BV_14_C(pump, new_phone):
    """IDS.TS.p1 §4.7; IDS 1.0.1 §3.7.2.8. Set an absolute TBR without a template and report it via Status Reader CP."""
    # setup: preamble and ready pump with known absolute TBR support
    phone, channel, command, _, reader = await _preamble(pump, new_phone, status_reader=True)
    features = await find_single_characteristic(channel, INSULIN_DELIVERY_SERVICE, IDD_FEATURES)
    value = await read_attribute(channel, features.declaration.value_handle)
    flags = int.from_bytes(value[5:8], "little")
    assert flags & 0x04, f"IDD Features 0x{flags:06x} does not declare absolute TBR support"
    await get_ready(pump, phone)
    _drain(channel)
    # procedure
    await _set_tbr_command(channel, command, TBR_RATE, TBR_MINUTES)
    try:
        reply = await _raw_status_reader(channel, reader, _op(GET_ACTIVE_BASAL_RATE))
        active = _parse_active_basal_rate(reply)
        # verdict
        assert active["flags"] & 0x01, f"Active Basal Rate Delivery Flags 0x{active['flags']:02x} has no TBR Present"
        assert active["tbr_type"] == ABSOLUTE_TBR, (
            f"TBR Type 0x{active['tbr_type']:02x}, expected Absolute 0x{ABSOLUTE_TBR:02x}"
        )
        assert active["tbr_rate"] == pytest.approx(TBR_RATE, abs=0.01), (
            f"TBR rate {active['tbr_rate']}, expected {TBR_RATE}"
        )
        assert active["tbr_duration"] == TBR_MINUTES, (
            f"TBR programmed duration {active['tbr_duration']} min, expected {TBR_MINUTES}"
        )
        assert 1 <= active["tbr_remaining"] <= TBR_MINUTES, (
            f"TBR remaining duration {active['tbr_remaining']} min, expected within 1..{TBR_MINUTES}"
        )
    finally:
        await pump.command("ib dispatch CancelTempBasal", r"[Dd]ispatched")


@pytest.mark.virtual_only
@pytest.mark.tc("IDS/SEN/CCP/BV-16-C")
async def test_IDS_SEN_CCP_BV_16_C(pump, new_phone):
    """IDS.TS.p1 §4.7; IDS 1.0.1 §3.7.2.9. Cancel an active TBR and verify no TBR remains."""
    # setup: preamble, ready pump and active TBR established with Set TBR Adjustment
    phone, channel, command, _, reader = await _preamble(pump, new_phone, status_reader=True)
    await get_ready(pump, phone)
    _drain(channel)
    await _set_tbr_command(channel, command, TBR_RATE, TBR_MINUTES)
    active = _parse_active_basal_rate(await _raw_status_reader(channel, reader, _op(GET_ACTIVE_BASAL_RATE)))
    assert active["flags"] & 0x01, "TBR was not active before Cancel TBR Adjustment"
    _drain(channel)
    # procedure
    request = _op(CANCEL_TBR)
    await _send_response_command(
        channel,
        command,
        request,
        _response_code(CANCEL_TBR, SUCCESS),
        "Cancel TBR Adjustment response",
    )
    # verdict
    reply = await _raw_status_reader(channel, reader, _op(GET_ACTIVE_BASAL_RATE))
    active = _parse_active_basal_rate(reply)
    assert active["flags"] & 0x01 == 0, (
        f"Active Basal Rate Delivery Flags 0x{active['flags']:02x} still has TBR Present after Cancel TBR"
    )


@pytest.mark.virtual_only
@pytest.mark.tc("IDS/SEN/CCP/BV-19-C")
async def test_IDS_SEN_CCP_BV_19_C(pump, new_phone):
    """IDS.TS.p1 §4.7.3 Table 4.15; IDS 1.0.1 §3.7.2.12. Set a supported fast bolus and report its ID."""
    # setup: preamble, ready pump and available bolus type from Get Available Boluses
    phone, channel, command, _, reader = await _preamble(pump, new_phone, status_reader=True)
    await get_ready(pump, phone)
    _drain(channel)
    await _send_command(channel, command, _op(GET_AVAILABLE_BOLUSES))
    available = await _expect_indication(
        channel,
        command.declaration.value_handle,
        _op(GET_AVAILABLE_BOLUSES_RESPONSE) + bytes([0x01]),
        "Get Available Boluses",
    )
    assert len(available) == 3 and available[2] & 0x01, "Get Available Boluses did not offer a fast bolus"
    _drain(channel)
    # procedure: Set Bolus without a bolus template
    bolus_id = await _start_bolus_command(channel, command, BOLUS_AMOUNT)
    try:
        # verdict: completed bolus is the programmed active bolus with the reported ID
        response = await _active_bolus_delivery_response(channel, reader, bolus_id)
        assert len(response) == 13, f"Get Active Bolus Delivery response is {len(response)} octets, expected 13"
        assert response[:2] == _op(0x0359), (
            f"Get Active Bolus Delivery response 0x{response.hex()}, expected opcode 0x0359"
        )
        assert response[2] == 0x04, (
            f"Active Bolus Delivery Flags 0x{response[2]:02x}, expected Bolus Activation Type present 0x04"
        )
        assert int.from_bytes(response[3:5], "little") == bolus_id, (
            f"Active Bolus Delivery Bolus ID {int.from_bytes(response[3:5], 'little')}, expected {bolus_id}"
        )
        assert response[5] == FAST_BOLUS, f"Active Bolus Delivery type 0x{response[5]:02x}, expected Fast"
        assert sfloat(response[6:8]) == pytest.approx(BOLUS_AMOUNT, abs=0.02), (
            f"Programmed bolus amount {sfloat(response[6:8])}, expected {BOLUS_AMOUNT}"
        )
        assert sfloat(response[8:10]) == 0, "Fast bolus has an extended amount"
        assert int.from_bytes(response[10:12], "little") == 0, "Fast bolus has a duration"
        assert response[12] == COMMANDED_BOLUS, (
            f"Active Bolus Delivery activation type 0x{response[12]:02x}, expected Commanded 0x{COMMANDED_BOLUS:02x}"
        )
    finally:
        await _cancel_bolus_shell(pump, bolus_id)


@pytest.mark.virtual_only
@pytest.mark.tc("IDS/SEN/CCPE/BI-07-C")
async def test_IDS_SEN_CCPE_BI_07_C(pump, new_phone):
    """IDS.TS.p1 §4.7.4; IDS 1.0.1 §3.7.2.12. A second active bolus is refused with Maximum Bolus Number reached."""
    # setup: preamble, ready pump and one active bolus at the maximum count
    phone, channel, command, _, _ = await _preamble(pump, new_phone)
    await get_ready(pump, phone)
    _drain(channel)
    first_id = await _start_bolus_command(channel, command, BOLUS_AMOUNT)
    try:
        _drain(channel)
        # procedure: write another Set Bolus while one is active
        request = _set_bolus_command(0.1)
        response = await _send_response_command(
            channel,
            command,
            request,
            _response_code(SET_BOLUS, MAXIMUM_BOLUS_NUMBER_REACHED),
            "Set Bolus maximum count response",
        )
        # verdict
        assert response == _response_code(SET_BOLUS, MAXIMUM_BOLUS_NUMBER_REACHED), (
            f"Set Bolus response 0x{response.hex()}, "
            f"expected Maximum Bolus Number reached 0x{_response_code(SET_BOLUS, MAXIMUM_BOLUS_NUMBER_REACHED).hex()}"
        )
        assert first_id != 0
    finally:
        await _cancel_bolus_shell(pump, first_id)


@pytest.mark.virtual_only
@pytest.mark.tc("IDS/SEN/CCP/BV-21-C")
async def test_IDS_SEN_CCP_BV_21_C(pump, new_phone):
    """IDS.TS.p1 §4.7.3; IDS 1.0.1 §3.7.2.13. Cancel a bolus and verify Get Active Bolus Delivery is not applicable."""
    # setup: preamble, ready pump and active bolus ID
    phone, channel, command, _, reader = await _preamble(pump, new_phone, status_reader=True)
    await get_ready(pump, phone)
    _drain(channel)
    bolus_id = await _start_bolus_command(channel, command, BOLUS_AMOUNT)
    try:
        _drain(channel)
        # procedure
        request = _op(CANCEL_BOLUS) + le16(bolus_id)
        expected = _op(CANCEL_BOLUS_RESPONSE) + le16(bolus_id)
        await _send_response_command(channel, command, request, expected, "Cancel Bolus response")
        # verdict: Get Active Bolus Delivery returns Procedure not applicable after cancellation
        expected_error = _status_reader_response_code(GET_ACTIVE_BOLUS_DELIVERY, PROCEDURE_NOT_APPLICABLE)
        _drain(channel)
        query = _op(GET_ACTIVE_BOLUS_DELIVERY) + le16(bolus_id) + bytes([PROGRAMMED])
        await _send_command(channel, reader, query)
        kind, handle, response = await channel.next_event()
        assert kind == "indication" and handle == reader.declaration.value_handle, (
            f"Get Active Bolus Delivery after Cancel unexpected {kind} on handle 0x{handle:04x}: 0x{response.hex()}"
        )
        assert response == expected_error, (
            f"Get Active Bolus Delivery after Cancel 0x{response.hex()}, expected 0x{expected_error.hex()}"
        )
    finally:
        await _cancel_bolus_shell(pump, bolus_id)


@pytest.mark.tc("IDS/SEN/CCP/BV-22-C")
async def test_IDS_SEN_CCP_BV_22_C(pump, new_phone):
    """IDS.TS.p1 §4.7.3; IDS 1.0.1 §3.7.2.14. Get Available Boluses returns a valid bolus type flag byte."""
    # setup: preamble
    _, channel, command, _, _ = await _preamble(pump, new_phone)
    _drain(channel)
    # procedure
    request = _op(GET_AVAILABLE_BOLUSES)
    await _send_command(channel, command, request)
    response = await _expect_indication(
        channel,
        command.declaration.value_handle,
        message="Get Available Boluses response",
    )
    # verdict
    assert response[:2] == _op(GET_AVAILABLE_BOLUSES_RESPONSE), (
        f"Get Available Boluses response 0x{response.hex()}, expected opcode 0x{GET_AVAILABLE_BOLUSES_RESPONSE:04x}"
    )
    assert len(response) == 3, f"Get Available Boluses Response is {len(response)} octets, expected 3"
    flags = response[2]
    assert flags & ~0x01 == 0, (
        f"Get Available Boluses Flags 0x{flags:02x} sets an unsupported bolus type or RFU bit"
    )


TEMPLATE_COUNT = 3


@pytest.mark.tc("IDS/SEN/CCP/BV-25-C")
async def test_IDS_SEN_CCP_BV_25_C(pump, new_phone):
    """IDS.TS.p1 §4.7.3; IDS 1.0.1 §3.7.2.17. Template status records precede the Command CP Success response."""
    # setup: preamble with Command Data notifications
    _, channel, command, data, _ = await _preamble(pump, new_phone)
    _drain(channel)
    # procedure
    await _send_command(channel, command, _op(GET_TEMPLATE_STATUS))
    records = []
    while True:
        kind, handle, value = await channel.next_event()
        if kind == "indication":
            expected = _response_code(GET_TEMPLATE_STATUS, SUCCESS)
            assert handle == command.declaration.value_handle, (
                f"Template Status indication handle 0x{handle:04x}, "
                f"expected 0x{command.declaration.value_handle:04x}"
            )
            assert value == expected, f"Template Status response 0x{value.hex()}, expected 0x{expected.hex()}"
            break
        assert kind == "notification" and handle == data.declaration.value_handle, (
            f"Template Status expected Command Data notification, got {kind} on handle 0x{handle:04x}: "
            f"0x{value.hex()}"
        )
        assert value[:2] == _op(GET_TEMPLATE_STATUS_RESPONSE), (
            f"Template Status notification opcode 0x{value[:2].hex()}, "
            f"expected 0x{_op(GET_TEMPLATE_STATUS_RESPONSE).hex()}"
        )
        records.append(_parse_template_status(value[2:]))
    # verdict
    assert records, "Get Template Status sent no Template Status and Details records"
    assert {record["type"] for record in records} == {BASAL_PROFILE_TYPE}, (
        f"Template Status reported types {sorted(record['type'] for record in records)}, "
        f"expected basal profile only"
    )
    for record in records:
        assert record["count"] == TEMPLATE_COUNT
        assert record["starting_number"] == 1, (
            f"Template Status Starting Template Number {record['starting_number']}, expected 1"
        )
        assert record["max_blocks"] == TEMPLATE_MAX_BLOCKS, (
            f"Template Status Max Number of Supported Time Blocks {record['max_blocks']}, "
            f"expected {TEMPLATE_MAX_BLOCKS}"
        )
        assert all(template["configurable"] for template in record["templates"])


@pytest.mark.tc("IDS/SEN/CCP/BV-27-C")
async def test_IDS_SEN_CCP_BV_27_C(pump, new_phone):
    """IDS.TS.p1 §4.7.3; IDS 1.0.1 §3.7.2.19. Activate the configured profile template and read it back as active."""
    # setup: preamble and configured template details from Get Template Status
    _, channel, command, data, _ = await _preamble(pump, new_phone)
    records = await _get_template_status(channel, command, data)
    template_number = _template_number(records)
    assert records[0]["templates"][0]["configured"], "basal profile template is not configured"
    _drain(channel)
    # procedure
    request = _op(ACTIVATE_PROFILE_TEMPLATES) + bytes([1, template_number])
    expected = _op(ACTIVATE_PROFILE_TEMPLATES_RESPONSE) + bytes([1, template_number])
    await _send_response_command(channel, command, request, expected, "Activate Profile Templates response")
    _drain(channel)
    # verdict: Get Activated Profile Templates reports the activated template
    await _send_command(channel, command, _op(GET_ACTIVATED_PROFILE_TEMPLATES))
    response = await _expect_indication(
        channel,
        command.declaration.value_handle,
        message="Get Activated Profile Templates response",
    )
    expected_active = _op(GET_ACTIVATED_PROFILE_TEMPLATES_RESPONSE) + bytes([1, template_number])
    assert response == expected_active, (
        f"Get Activated Profile Templates response 0x{response.hex()}, expected 0x{expected_active.hex()}"
    )


@pytest.mark.tc("IDS/SEN/CCP/BV-28-C")
async def test_IDS_SEN_CCP_BV_28_C(pump, new_phone):
    """IDS.TS.p1 §4.7.3; IDS 1.0.1 §3.7.2.20. Get Activated Profile Templates reports zero before activation and the template after."""
    # setup: preamble, record prior active template, STOP therapy, at least one configured template and none active
    _, channel, command, data, _ = await _preamble(pump, new_phone)
    _drain(channel)
    await _send_command(channel, command, _op(GET_ACTIVATED_PROFILE_TEMPLATES))
    prior = await _expect_indication(
        channel, command.declaration.value_handle, message="prior Get Activated Profile Templates response"
    )
    expected_zero = _op(GET_ACTIVATED_PROFILE_TEMPLATES_RESPONSE) + b"\x00"
    if prior == expected_zero:
        original_active = None
    else:
        assert len(prior) == 4 and prior[:3] == _op(GET_ACTIVATED_PROFILE_TEMPLATES_RESPONSE) + b"\x01", (
            f"unexpected prior Get Activated Profile Templates response 0x{prior.hex()}"
        )
        original_active = prior[3]
    records = await _get_template_status(channel, command, data)
    start = _template_number(records)
    templates = records[0]["templates"]
    template_number = (
        original_active
        if original_active is not None and templates[original_active - start]["configured"]
        else next(number for number, status in enumerate(templates, start) if status["configured"])
    )

    async def _read_activated():
        _drain(channel)
        await _send_command(channel, command, _op(GET_ACTIVATED_PROFILE_TEMPLATES))
        return await _expect_indication(
            channel, command.declaration.value_handle, message="Get Activated Profile Templates"
        )

    try:
        await pump.command("ib dispatch StopTherapy", r"Dispatched StopTherapy")
        await pump.command("ib dispatch ClearActiveBasalTemplate", r"Dispatched ClearActiveBasalTemplate")
        await wait_until(_read_activated, expected_zero, timeout=5)
        _drain(channel)
        # procedure steps 1-3: Get Activated Profile Templates with zero active
        await _send_command(channel, command, _op(GET_ACTIVATED_PROFILE_TEMPLATES))
        initial = await _expect_indication(
            channel, command.declaration.value_handle, message="initial Get Activated Profile Templates response"
        )
        assert initial == expected_zero, (
            f"initial Get Activated Profile Templates response 0x{initial.hex()}, expected 0x{expected_zero.hex()}"
        )
        # procedure step 4: activate the configured template (CCP/BV-27-C)
        _drain(channel)
        await _send_response_command(
            channel,
            command,
            _op(ACTIVATE_PROFILE_TEMPLATES) + bytes([1, template_number]),
            _op(ACTIVATE_PROFILE_TEMPLATES_RESPONSE) + bytes([1, template_number]),
            "Activate Profile Templates response",
        )
        # procedure steps 5-8 & verdict: Get Activated Profile Templates reports the activated template
        _drain(channel)
        await _send_command(channel, command, _op(GET_ACTIVATED_PROFILE_TEMPLATES))
        after = await _expect_indication(
            channel, command.declaration.value_handle, message="post-activation Get Activated Profile Templates response"
        )
        expected_active = _op(GET_ACTIVATED_PROFILE_TEMPLATES_RESPONSE) + bytes([1, template_number])
        assert after == expected_active, (
            f"Get Activated Profile Templates response 0x{after.hex()}, expected 0x{expected_active.hex()}"
        )
    finally:
        if original_active is not None:
            _drain(channel)
            await _send_response_command(
                channel,
                command,
                _op(ACTIVATE_PROFILE_TEMPLATES) + bytes([1, original_active]),
                _op(ACTIVATE_PROFILE_TEMPLATES_RESPONSE) + bytes([1, original_active]),
                "restore prior active template",
            )
        else:
            await pump.command("ib dispatch StopTherapy", r"Dispatched StopTherapy")
            await pump.command("ib dispatch ClearActiveBasalTemplate", r"Dispatched ClearActiveBasalTemplate")
            await wait_until(_read_activated, expected_zero, timeout=5)


@pytest.mark.tc("IDS/SEN/CCP/BV-26-C")
async def test_IDS_SEN_CCP_BV_26_C(pump, new_phone):
    """IDS.TS.p1 §4.7.3; IDS 1.0.1 §3.7.2.18. Reset Template Status resets a configured configurable template."""
    # Setup: find a configurable inactive slot and configure it if needed.
    _, channel, command, data, _ = await _preamble(pump, new_phone)
    records = await _get_template_status(channel, command, data)
    await _send_command(channel, command, _op(GET_ACTIVATED_PROFILE_TEMPLATES))
    active = await _expect_indication(
        channel, command.declaration.value_handle, message="Get Activated Profile Templates"
    )
    assert active[:3] == _op(GET_ACTIVATED_PROFILE_TEMPLATES_RESPONSE) + b"\x01" and len(active) == 4
    start = _template_number(records)
    template_number, template = next(
        (number, status)
        for number, status in enumerate(records[0]["templates"], start)
        if status["configurable"] and number != active[3]
    )
    original = None
    if template["configured"]:
        original, _, _ = await _read_profile_raw(channel, command, data, template_number)
    else:
        await _write_profile(channel, command, [(1440, 0.5)], template_number)
        records = await _get_template_status(channel, command, data)
        assert records[0]["templates"][template_number - start]["configured"]

    try:
        # Procedure and verdict: the reset response names the slot, then status shows it unconfigured.
        operand = bytes([1, template_number])
        await _send_response_command(
            channel,
            command,
            _op(RESET_TEMPLATE_STATUS) + operand,
            _op(RESET_TEMPLATE_STATUS_RESPONSE) + operand,
            "Reset Template Status response",
        )
        records = await _get_template_status(channel, command, data)
        assert not records[0]["templates"][template_number - start]["configured"]
        assert records[0]["templates"][active[3] - start]["configured"]
    finally:
        if original is not None:
            await _write_profile_raw(channel, command, original, template_number)


BI_02_PATTERNS = [
    pytest.param(
        0x99,
        "RFU",
        id="pattern_1_rfu",
        marks=pytest.mark.tc("IDS/SEN/CCPE/BI-02-C", variant="pattern_1_rfu"),
    ),
    pytest.param(
        0x0F,
        "Undetermined",
        id="pattern_2_undetermined",
        marks=pytest.mark.tc("IDS/SEN/CCPE/BI-02-C", variant="pattern_2_undetermined"),
    ),
]

BI_03_BLOCK = (1440, 1.0)
BI_03_PATTERNS = [
    pytest.param(
        "template number out of range",
        _profile_record([BI_03_BLOCK], 1, last=False, template=TEMPLATE_COUNT + 1),
        id="pattern_1_template_number_out_of_range",
        marks=pytest.mark.tc("IDS/SEN/CCPE/BI-03-C", variant="pattern_1_template_number_out_of_range"),
    ),
    pytest.param(
        "first block index 0",
        _profile_record([BI_03_BLOCK], 0, last=False),
        id="pattern_2_first_index_zero",
        marks=pytest.mark.tc("IDS/SEN/CCPE/BI-03-C", variant="pattern_2_first_index_zero"),
    ),
    pytest.param(
        "first block index above maximum",
        _profile_record([BI_03_BLOCK], TEMPLATE_MAX_BLOCKS + 1, last=False),
        id="pattern_3_first_index_above_max",
        marks=pytest.mark.tc("IDS/SEN/CCPE/BI-03-C", variant="pattern_3_first_index_above_max"),
    ),
    pytest.param(
        "time block count above maximum",
        _profile_record([BI_03_BLOCK, BI_03_BLOCK, BI_03_BLOCK], TEMPLATE_MAX_BLOCKS - 1, last=False),
        id="pattern_4_block_count_above_max",
        marks=pytest.mark.tc("IDS/SEN/CCPE/BI-03-C", variant="pattern_4_block_count_above_max"),
    ),
]

BI_06_PATTERNS = [
    pytest.param(
        "total duration below 24 h",
        [(_profile_record([(60, 1.0)], 1, last=True), _response_code(WRITE_BASAL_PROFILE, PLAUSIBILITY_CHECK_FAILED))],
        id="pattern_1_total_below_24h",
        marks=pytest.mark.tc("IDS/SEN/CCPE/BI-06-C", variant="pattern_1_total_below_24h"),
    ),
    pytest.param(
        "total duration above 24 h",
        [
            (
                _profile_record([(1440, 1.0), (1, 1.0)], 1, last=True),
                _response_code(WRITE_BASAL_PROFILE, PLAUSIBILITY_CHECK_FAILED),
            )
        ],
        id="pattern_2_total_above_24h",
        marks=pytest.mark.tc("IDS/SEN/CCPE/BI-06-C", variant="pattern_2_total_above_24h"),
    ),
    pytest.param(
        "gap between time blocks with 24 h total",
        [
            (_profile_record([(600, 1.0)], 1, last=False), _op(WRITE_BASAL_PROFILE_RESPONSE) + bytes([0, 1, 1])),
            (_profile_record([(840, 1.0)], 3, last=True), _response_code(WRITE_BASAL_PROFILE, PLAUSIBILITY_CHECK_FAILED)),
        ],
        id="pattern_3_gap_with_24h_total",
        marks=pytest.mark.tc("IDS/SEN/CCPE/BI-06-C", variant="pattern_3_gap_with_24h_total"),
    ),
]


@pytest.mark.parametrize(("state", "label"), BI_02_PATTERNS)
async def test_IDS_SEN_CCPE_BI_02_C(pump, new_phone, state, label):
    """IDS.TS.p1 §4.7.4 Table 4.17; IDS 1.0.1 §3.7.2.2. RFU and Undetermined therapy states return Invalid Operand."""
    # setup: preamble
    _, channel, command, _, _ = await _preamble(pump, new_phone)
    # procedure: write the selected Test Pattern from Table 4.17
    _drain(channel)
    await _send_command(channel, command, _op(SET_THERAPY_CONTROL_STATE) + bytes([state]))
    kind, handle, response = await channel.next_event()
    assert kind == "indication" and handle == command.declaration.value_handle, (
        f"Set Therapy Control State {label} unexpected {kind} on handle 0x{handle:04x}: 0x{response.hex()}"
    )
    # verdict
    expected = _response_code(SET_THERAPY_CONTROL_STATE, INVALID_OPERAND)
    assert response == expected, (
        f"Set Therapy Control State {label} (0x{state:02x}) response 0x{response.hex()}, "
        f"expected Invalid Operand 0x{expected.hex()}"
    )


@pytest.mark.parametrize(("label", "write_request"), BI_03_PATTERNS)
async def test_IDS_SEN_CCPE_BI_03_C(pump, new_phone, label, write_request):
    """IDS.TS.p1 §4.7.4 Table 4.18; IDS 1.0.1 §3.7.2.7. Out-of-range profile record parameters return Parameter out of range."""
    # setup: preamble and template details from Get Template Status
    _, channel, command, data, _ = await _preamble(pump, new_phone)
    records = await _get_template_status(channel, command, data)
    _template_number(records)
    assert records[0]["templates"][0]["configurable"], "basal profile template is not configurable"
    # procedure: write the selected Test Pattern from Table 4.18
    _drain(channel)
    await _send_command(channel, command, write_request)
    kind, handle, response = await channel.next_event()
    assert kind == "indication" and handle == command.declaration.value_handle, (
        f"Write Basal Profile {label} unexpected {kind} on handle 0x{handle:04x}: 0x{response.hex()}"
    )
    # verdict
    expected = _response_code(WRITE_BASAL_PROFILE, PARAMETER_OUT_OF_RANGE)
    assert response == expected, (
        f"Write Basal Profile {label} response 0x{response.hex()}, "
        f"expected Parameter out of range 0x{expected.hex()}"
    )


@pytest.mark.parametrize(("label", "steps"), BI_06_PATTERNS)
async def test_IDS_SEN_CCPE_BI_06_C(pump, new_phone, label, steps):
    """IDS.TS.p1 §4.7.4 Table 4.20; IDS 1.0.1 §3.7.2.7. End-of-transaction plausibility failures return 0x75."""
    # setup: preamble and template details from Get Template Status
    _, channel, command, data, _ = await _preamble(pump, new_phone)
    records = await _get_template_status(channel, command, data)
    _template_number(records)
    assert records[0]["templates"][0]["configurable"], "basal profile template is not configurable"
    # procedure: start a transaction with the selected Test Pattern from Table 4.20
    _drain(channel)
    for write_request, expected in steps:
        await _send_command(channel, command, write_request)
        kind, handle, response = await channel.next_event()
        assert kind == "indication" and handle == command.declaration.value_handle, (
            f"Write Basal Profile {label} unexpected {kind} on handle 0x{handle:04x}: 0x{response.hex()}"
        )
        # verdict
        assert response == expected, (
            f"Write Basal Profile {label} response 0x{response.hex()}, expected 0x{expected.hex()}"
        )


def _bv01_status_value(state=RUN):
    return bytes([state, 0x33, 0xFF, 0x07, 0x01])


async def test_bv01_exchange_accepts_ordered_valid_pair():
    status_handle, command_handle = 0x0012, 0x0028
    status = _bv01_status_value()
    response = _response_code(SET_THERAPY_CONTROL_STATE, SUCCESS)
    events = [("indication", status_handle, status), ("indication", command_handle, response)]
    _verify_bv01_exchange(events, status, status_handle, command_handle)


async def test_bv01_exchange_rejects_wrong_response():
    status_handle, command_handle = 0x0012, 0x0028
    status = _bv01_status_value()
    error_response = _response_code(SET_THERAPY_CONTROL_STATE, INVALID_OPERAND)
    events = [("indication", status_handle, status), ("indication", command_handle, error_response)]
    with pytest.raises(AssertionError, match="Set Therapy Control State response") as error:
        _verify_bv01_exchange(events, status, status_handle, command_handle)
    assert BV01_ORDER_ERROR not in str(error.value)


async def test_bv01_exchange_rejects_missing_status():
    status_handle, command_handle = 0x0012, 0x0028
    status = _bv01_status_value()
    response = _response_code(SET_THERAPY_CONTROL_STATE, SUCCESS)
    events = [("indication", command_handle, response), None]
    with pytest.raises(AssertionError, match="expected IDD Status indication and Command CP response") as error:
        _verify_bv01_exchange(events, status, status_handle, command_handle)
    assert BV01_ORDER_ERROR not in str(error.value)


async def test_bv01_exchange_rejects_unrelated_traffic():
    status_handle, command_handle = 0x0012, 0x0028
    status = _bv01_status_value()
    response = _response_code(SET_THERAPY_CONTROL_STATE, SUCCESS)
    events = [("notification", status_handle, b"\xde\xad"), ("indication", command_handle, response)]
    with pytest.raises(AssertionError, match="expected IDD Status and Command CP indications") as error:
        _verify_bv01_exchange(events, status, status_handle, command_handle)
    assert BV01_ORDER_ERROR not in str(error.value)


async def test_bv01_exchange_reversed_valid_pair_matches_reviewed_deviation():
    status_handle, command_handle = 0x0012, 0x0028
    status = _bv01_status_value()
    response = _response_code(SET_THERAPY_CONTROL_STATE, SUCCESS)
    events = [("indication", command_handle, response), ("indication", status_handle, status)]
    with pytest.raises(AssertionError, match=BV01_ORDER_ERROR):
        _verify_bv01_exchange(events, status, status_handle, command_handle)


async def test_snooze_pending_verdict_rejects_early_expiry():
    value = bytes([ANNUNCIATION_PRESENT]) + le16(7) + le16(OCCLUSION) + bytes([PENDING])
    with pytest.raises(AssertionError, match="Pending indication arrived after 0.001 s"):
        _verify_snooze_pending(
            100.0,
            100.001,
            "indication",
            0x0012,
            value,
            annunciation_handle=0x0012,
            instance_id=7,
        )


async def test_snooze_pending_verdict_accepts_rounded_period():
    value = bytes([ANNUNCIATION_PRESENT]) + le16(7) + le16(OCCLUSION) + bytes([PENDING])
    _verify_snooze_pending(
        100.0,
        100.0 + SNOOZE_SECONDS - SNOOZE_ROUNDING_ALLOWANCE,
        "indication",
        0x0012,
        value,
        annunciation_handle=0x0012,
        instance_id=7,
    )


@pytest.mark.parametrize(
    ("template_offset", "second_index"),
    [
        pytest.param(
            1, 4, id="different_template", marks=pytest.mark.tc("IDS/SEN/CCPE/BI-05-C", variant="different_template")
        ),
        pytest.param(
            0, 1, id="repeated_first_index", marks=pytest.mark.tc("IDS/SEN/CCPE/BI-05-C", variant="repeated_first_index")
        ),
        pytest.param(
            0, 2, id="first_index_two", marks=pytest.mark.tc("IDS/SEN/CCPE/BI-05-C", variant="first_index_two")
        ),
    ],
)
async def test_IDS_SEN_CCPE_BI_05_C(pump, new_phone, template_offset, second_index):
    """IDS.TS.p1 §4.7.4 Table 4.19: a second non-final write fails the within-transaction plausibility check."""
    _, channel, command, data, _ = await _preamble(pump, new_phone)
    records = await _get_template_status(channel, command, data)
    template_number = _template_number(records)
    assert records[0]["count"] > 1
    assert records[0]["templates"][0]["configurable"]

    first = _profile_record(PROFILE[:3], 1, last=False, template=template_number)
    expected = _op(WRITE_BASAL_PROFILE_RESPONSE) + bytes([0, template_number, 1])
    await _send_response_command(channel, command, first, expected, "First non-final profile write")
    second = _profile_record(PROFILE[3:], second_index, last=False, template=template_number + template_offset)
    await _send_response_command(
        channel,
        command,
        second,
        _response_code(WRITE_BASAL_PROFILE, PLAUSIBILITY_CHECK_FAILED),
        "Second non-final profile write",
    )
    assert await _get_template_status(channel, command, data) == records


@pytest.mark.tc("IDS/SEN/CBE/BI-04-C")
async def test_IDS_SEN_CBE_BI_04_C(pump, new_phone):
    """IDS.TS.p1 §4.10: a failed transaction leaves the configurable slot unconfigured and unreadable."""
    _, channel, command, data, _ = await _preamble(pump, new_phone)
    records = await _get_template_status(channel, command, data)
    start = _template_number(records)
    template_number = next(
        number
        for number, status in enumerate(records[0]["templates"], start)
        if status["configurable"] and not status["configured"]
    )
    short_profile = _profile_record([(60, 0.5)], 1, last=True, template=template_number)
    await _send_response_command(
        channel,
        command,
        short_profile,
        _response_code(WRITE_BASAL_PROFILE, PLAUSIBILITY_CHECK_FAILED),
        "Final profile write shorter than 24 hours",
    )
    assert await _get_template_status(channel, command, data) == records
    await _send_response_command(
        channel,
        command,
        _op(READ_BASAL_PROFILE) + bytes([template_number]),
        _response_code(READ_BASAL_PROFILE, PROCEDURE_NOT_APPLICABLE),
        "Read unconfigured profile",
    )


@pytest.mark.tc("IDS/SEN/CCPE/BI-08-C")
async def test_IDS_SEN_CCPE_BI_08_C(pump, new_phone):
    """IDS.TS.p1 §4.7.4; IDS 1.0.1 §3.7.2.19. Activate Profile Templates rejects an unconfigured template and leaves none active."""
    # setup: preamble, record prior active template, STOP therapy, one configured and one unconfigured template, zero active
    _, channel, command, data, _ = await _preamble(pump, new_phone)
    _drain(channel)
    await _send_command(channel, command, _op(GET_ACTIVATED_PROFILE_TEMPLATES))
    prior = await _expect_indication(
        channel, command.declaration.value_handle, message="prior Get Activated Profile Templates response"
    )
    original_active = (
        prior[3]
        if len(prior) == 4 and prior[:3] == _op(GET_ACTIVATED_PROFILE_TEMPLATES_RESPONSE) + b"\x01"
        else None
    )
    records = await _get_template_status(channel, command, data)
    start = _template_number(records)
    templates = records[0]["templates"]
    configured_number = (
        original_active
        if original_active is not None and templates[original_active - start]["configured"]
        else next(number for number, status in enumerate(templates, start) if status["configured"])
    )
    unconfigured_number = next(
        (number for number, status in enumerate(templates, start) if not status["configured"]), None
    )
    saved_slot: tuple[int, list[tuple[int, bytes]], list[tuple[int, float]]] | None = None
    try:
        if unconfigured_number is None:
            unconfigured_number = next(
                number
                for number, status in enumerate(templates, start)
                if status["configurable"] and number != configured_number and number != original_active
            )
            saved_raw, saved_blocks, _ = await _read_profile_raw(channel, command, data, unconfigured_number)
            saved_slot = (unconfigured_number, saved_raw, saved_blocks)
            await _send_response_command(
                channel,
                command,
                _op(RESET_TEMPLATE_STATUS) + bytes([1, unconfigured_number]),
                _op(RESET_TEMPLATE_STATUS_RESPONSE) + bytes([1, unconfigured_number]),
                "reset inactive template to unconfigured",
            )
        await pump.command("ib dispatch StopTherapy", r"Dispatched StopTherapy")
        await pump.command("ib dispatch ClearActiveBasalTemplate", r"Dispatched ClearActiveBasalTemplate")

        async def _read_activated():
            _drain(channel)
            await _send_command(channel, command, _op(GET_ACTIVATED_PROFILE_TEMPLATES))
            return await _expect_indication(
                channel, command.declaration.value_handle, message="Get Activated Profile Templates"
            )

        await wait_until(_read_activated, _op(GET_ACTIVATED_PROFILE_TEMPLATES_RESPONSE) + b"\x00", timeout=5)
        # procedure steps 1-3: Activate Profile Templates with configured + unconfigured templates
        _drain(channel)
        await _send_response_command(
            channel,
            command,
            _op(ACTIVATE_PROFILE_TEMPLATES) + bytes([2, configured_number, unconfigured_number]),
            _response_code(ACTIVATE_PROFILE_TEMPLATES, PROCEDURE_NOT_APPLICABLE),
            "Activate Profile Templates with unconfigured template",
        )
        # procedure steps 4-7 & verdict: Get Activated Profile Templates still reports 0 active
        _drain(channel)
        await _send_command(channel, command, _op(GET_ACTIVATED_PROFILE_TEMPLATES))
        response = await _expect_indication(
            channel, command.declaration.value_handle, message="Get Activated Profile Templates response"
        )
        expected_zero = _op(GET_ACTIVATED_PROFILE_TEMPLATES_RESPONSE) + b"\x00"
        assert response == expected_zero, (
            f"Get Activated Profile Templates response 0x{response.hex()}, expected 0x{expected_zero.hex()}"
        )
    finally:
        if saved_slot is not None:
            slot_number, saved_raw, saved_blocks = saved_slot
            await _restore_profile(channel, command, data, slot_number, saved_raw, saved_blocks)
        if original_active is not None:
            _drain(channel)
            await _send_response_command(
                channel,
                command,
                _op(ACTIVATE_PROFILE_TEMPLATES) + bytes([1, original_active]),
                _op(ACTIVATE_PROFILE_TEMPLATES_RESPONSE) + bytes([1, original_active]),
                "restore prior active template",
            )


async def test_basal_profile_restore_preserves_non_hundredth_rate(pump, new_phone):
    _, channel, command, data, _ = await _preamble(pump, new_phone)
    records = await _get_template_status(channel, command, data)
    template_number = _template_number(records)
    original_raw, original, _ = await _read_profile_raw(channel, command, data, template_number)
    eighth_raw = [(1440, bytes.fromhex("7dd0"))]  # SFLOAT 0.125 U/h
    try:
        await _write_profile_raw(channel, command, eighth_raw, template_number)
        written_raw, written_blocks, _ = await _read_profile_raw(channel, command, data, template_number)
        assert sfloat(written_raw[0][1]) == pytest.approx(0.125), (
            f"0.125 U/h profile read rate {sfloat(written_raw[0][1])}, expected 0.125"
        )
        await _write_profile(channel, command, PROFILE, template_number)
        await _restore_profile(channel, command, data, template_number, written_raw, written_blocks)
        restored_raw, _, _ = await _read_profile_raw(channel, command, data, template_number)
        assert restored_raw == written_raw, (
            f"restored non-hundredth rate raw blocks {restored_raw}, expected {written_raw}"
        )
        assert sfloat(restored_raw[0][1]) == pytest.approx(0.125), (
            f"restored rate {sfloat(restored_raw[0][1])}, expected 0.125"
        )
    finally:
        await _restore_profile(channel, command, data, template_number, original_raw, original)
