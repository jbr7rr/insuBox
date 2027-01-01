"""Insulin Delivery Service Record Access Control Point conformance tests from IDS.TS.p1 §4.8."""

import asyncio
import calendar
import struct
from dataclasses import dataclass

import pytest
from bumble import att

from ble_common.ggit import (
    AttChannel,
    cccd_handle,
    configure_cccd,
    find_single_characteristic,
    read_attribute,
    write_characteristic_value,
)
from ble_common.phone import (
    IDD_COMMAND,
    IDD_HISTORY_DATA,
    IDD_RECORD_ACCESS,
    INSULIN_DELIVERY_SERVICE,
)
from ble_common.steps import (
    CANCEL_TBR,
    STOP,
    get_ready,
    le16,
    paired_phone,
    raise_alarm,
    read_therapy,
    set_tbr,
    set_time_zone,
    units,
    wait_until,
)
from recording import record_step

pytestmark = pytest.mark.asyncio

RESPONSE_CODE = 0x0F
REPORT_RECORDS = 0x33
ABORT = 0x55
REPORT_NUMBER = 0x5A
NUMBER_RESPONSE = 0x66

NULL_OPERATOR = 0x0F
ALL_RECORDS = 0x33
LESS_OR_EQUAL = 0x3C
GREATER_OR_EQUAL = 0x55
WITHIN_RANGE = 0x5A
FIRST_RECORD = 0x66
LAST_RECORD = 0x69

SEQUENCE_FILTER = 0x0F
REFERENCE_TIME_FILTER = 0x33
NON_REFERENCE_TIME_FILTER = 0x3C
RFU_HAMMING_VALUE = 0x99

SUCCESS = 0xF0
NO_RECORDS_FOUND = 0x06
INVALID_OPERATOR = 0x03
OPERATOR_NOT_SUPPORTED = 0x04
OPERAND_NOT_SUPPORTED = 0x09

REFERENCE_TIME_EVENT = 0x000F

COMMAND_RESPONSE_CODE = 0x0F55
COMMAND_SUCCESS = 0x0F
SET_TBR_OPCODE = 0x0FFF
CANCEL_TBR_OPCODE = 0x1111
TBR_RATE = 0.5
TBR_MINUTES = 30
LARGE_HISTORY_RECORDS = 100
LARGE_HISTORY_TBR_PAIRS = 17
HISTORY_ENTRY_NUMBER_RESERVATION = 4
EVENT_TIMEOUT = 10
STOPPED_NOTIFICATION_WAIT = 0.5

SET_THERAPY_CONTROL_STATE_OPCODE = 0x0F5A
STOP_THERAPY_STATE = 0x33
SET_BOLUS_OPCODE = 0x114B
SET_BOLUS_RESPONSE = 0x1177
FAST_BOLUS = 0x33
COMMANDED_BOLUS = 0x5A
WRITE_BASAL_PROFILE_OPCODE = 0x0FCC
WRITE_BASAL_PROFILE_RESPONSE = 0x0FF0
BOLUS_AMOUNT = 0.2
PROFILE_RATE = 1.0
PROFILE_CHANGED_RATE = 1.1
OCCLUSION_ALARM = 0x003C
OPERATIONAL_PRIMING = 0x5A
OPERATIONAL_READY = 0x96

BOLUS_PROGRAMMED_1 = 0x005A
BOLUS_PROGRAMMED_2 = 0x0066
BOLUS_DELIVERED_1 = 0x0069
BOLUS_DELIVERED_2 = 0x0096
BASAL_RATE_CHANGED_EVENT = 0x0099
TBR_STARTED_EVENT = 0x00A5
TBR_ENDED_EVENT = 0x00AA
TBR_CHANGED_EVENT = 0x00C3
BASAL_PROFILE_TIME_BLOCK_CHANGED_EVENT = 0x00F0
TOTAL_DAILY_INSULIN_EVENT = 0x00FF
THERAPY_STATE_CHANGED_EVENT = 0x0303
ANNUNCIATION_STATUS_CHANGED_1 = 0x033F
ANNUNCIATION_STATUS_CHANGED_2 = 0x0356
PRIMING_DONE_EVENT = 0x039A

FILTER_TYPES = (
    ("sequence", SEQUENCE_FILTER),
    ("reference_time", REFERENCE_TIME_FILTER),
    ("non_reference_time", NON_REFERENCE_TIME_FILTER),
)
OPERATORS = (
    ("all_records", ALL_RECORDS),
    ("less_or_equal", LESS_OR_EQUAL),
    ("greater_or_equal", GREATER_OR_EQUAL),
    ("within_range", WITHIN_RANGE),
    ("first_record", FIRST_RECORD),
    ("last_record", LAST_RECORD),
)


@dataclass(frozen=True)
class HistoryRecord:
    event_type: int
    number: int
    relative_offset: int
    raw: bytes


def _op(code):
    return struct.pack("<H", code)


def _response_code(request_opcode, code):
    return bytes([RESPONSE_CODE, NULL_OPERATOR, request_opcode, code])


def _command_response(opcode, code=COMMAND_SUCCESS):
    return _op(COMMAND_RESPONSE_CODE) + _op(opcode) + bytes([code])


def _parse_history_record(value, label="IDD History Data notification"):
    assert len(value) >= 8, f"{label} is {len(value)} octets, expected at least 8"
    return HistoryRecord(
        event_type=int.from_bytes(value[0:2], "little"),
        number=int.from_bytes(value[2:6], "little"),
        relative_offset=int.from_bytes(value[6:8], "little"),
        raw=value,
    )


def _filter_request(opcode, operator, filter_type, *, minimum, maximum):
    request = bytes([opcode, operator, filter_type])
    if operator == LESS_OR_EQUAL:
        return request + maximum.to_bytes(4, "little")
    if operator == GREATER_OR_EQUAL:
        return request + minimum.to_bytes(4, "little")
    if operator == WITHIN_RANGE:
        return request + minimum.to_bytes(4, "little") + maximum.to_bytes(4, "little")
    return request


def _drain(channel):
    while not channel.events.empty():
        channel.events.get_nowait()


def _att_error_code(raw, request_opcode, handle, message):
    assert raw and raw[0] == 0x01, f"{message}: expected ATT Error Response, got {raw.hex()}"
    assert len(raw) == 5, f"{message}: malformed ATT Error Response {raw.hex()}"
    assert raw[1] == request_opcode, (
        f"{message}: ATT Error Response names request opcode 0x{raw[1]:02x}, "
        f"expected 0x{request_opcode:02x}"
    )
    got_handle = struct.unpack_from("<H", raw, 2)[0]
    assert got_handle == handle, (
        f"{message}: ATT Error Response handle 0x{got_handle:04x}, expected 0x{handle:04x}"
    )
    return raw[4]


async def _preamble(pump, new_phone, *, command=False):
    phone = await paired_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    racp = await find_single_characteristic(channel, INSULIN_DELIVERY_SERVICE, IDD_RECORD_ACCESS)
    history = await find_single_characteristic(channel, INSULIN_DELIVERY_SERVICE, IDD_HISTORY_DATA)
    disabled, enabled = await configure_cccd(channel, racp, b"\x02\x00")
    assert disabled == b"\x00\x00", f"RACP disabled CCCD 0x{disabled.hex()}, expected 0x0000"
    assert enabled == b"\x02\x00", f"RACP enabled CCCD 0x{enabled.hex()}, expected 0x0200"
    disabled, enabled = await configure_cccd(channel, history, b"\x01\x00")
    assert disabled == b"\x00\x00", f"History Data disabled CCCD 0x{disabled.hex()}, expected 0x0000"
    assert enabled == b"\x01\x00", f"History Data enabled CCCD 0x{enabled.hex()}, expected 0x0100"
    command_characteristic = None
    if command:
        command_characteristic = await find_single_characteristic(channel, INSULIN_DELIVERY_SERVICE, IDD_COMMAND)
        disabled, enabled = await configure_cccd(channel, command_characteristic, b"\x02\x00")
        assert disabled == b"\x00\x00", f"Command CP disabled CCCD 0x{disabled.hex()}, expected 0x0000"
        assert enabled == b"\x02\x00", f"Command CP enabled CCCD 0x{enabled.hex()}, expected 0x0200"
    return phone, channel, racp, history, command_characteristic


async def _collect_racp_response(channel, racp, history, timeout=EVENT_TIMEOUT):
    notifications = []
    while True:
        kind, handle, value = await channel.next_event(timeout=timeout)
        if kind == "notification":
            assert handle == history.declaration.value_handle, (
                f"IDD History Data notification on handle 0x{handle:04x}, "
                f"expected 0x{history.declaration.value_handle:04x}"
            )
            notifications.append(_parse_history_record(value))
            continue
        assert kind == "indication", (
            f"expected IDD History Data notification or RACP indication, got {kind} "
            f"on handle 0x{handle:04x} value 0x{value.hex()}"
        )
        assert handle == racp.declaration.value_handle, (
            f"RACP indication on handle 0x{handle:04x}, "
            f"expected 0x{racp.declaration.value_handle:04x}"
        )
        return notifications, value


async def _request_racp(channel, racp, history, request):
    _drain(channel)
    await write_characteristic_value(channel, racp.declaration.value_handle, request)
    return await _collect_racp_response(channel, racp, history)


async def _capture_all_records(channel, racp, history):
    request = bytes([REPORT_RECORDS, ALL_RECORDS, SEQUENCE_FILTER])
    notifications, response = await _request_racp(channel, racp, history, request)
    success = _response_code(REPORT_RECORDS, SUCCESS)
    no_records = _response_code(REPORT_RECORDS, NO_RECORDS_FOUND)
    if response == no_records:
        assert notifications == [], "Report Stored Records indicated No Records Found after sending notifications"
        return []
    assert response == success, (
        f"Report Stored Records response 0x{response.hex()}, expected Success 0x{success.hex()} "
        f"or No Records Found 0x{no_records.hex()}"
    )
    return notifications


async def _prepare_known_history(pump, new_phone):
    phone, channel, racp, history, _ = await _preamble(pump, new_phone)
    await get_ready(pump, phone)
    known = await _capture_all_records(channel, racp, history)
    assert len(known) >= 5, f"setup generated {len(known)} history records, expected at least 5"
    assert any(record.event_type == REFERENCE_TIME_EVENT for record in known), (
        "setup history has no Reference Time event"
    )
    assert any(record.event_type != REFERENCE_TIME_EVENT for record in known), (
        "setup history has no non-Reference-Time event"
    )
    return channel, racp, history, known


async def _send_command(channel, command, request, expected, message):
    await write_characteristic_value(channel, command.declaration.value_handle, request)
    kind, handle, value = await channel.next_event(timeout=EVENT_TIMEOUT)
    assert kind == "indication" and handle == command.declaration.value_handle, (
        f"{message}: got {kind} on handle 0x{handle:04x} value 0x{value.hex()}"
    )
    assert value == expected, f"{message}: response 0x{value.hex()}, expected 0x{expected.hex()}"


async def _history_count(channel, racp, history):
    request = bytes([REPORT_NUMBER, ALL_RECORDS, SEQUENCE_FILTER])
    notifications, response = await _request_racp(channel, racp, history, request)
    assert notifications == [], "Report Number of Stored Records sent History Data notifications"
    assert len(response) == 6, (
        f"Number of Stored Records response is {len(response)} octets, expected 6: 0x{response.hex()}"
    )
    assert response[:2] == bytes([NUMBER_RESPONSE, NULL_OPERATOR]), (
        f"Number of Stored Records response prefix 0x{response[:2].hex()}, "
        f"expected 0x{NUMBER_RESPONSE:02x}{NULL_OPERATOR:02x}"
    )
    return int.from_bytes(response[2:6], "little")


async def _prepare_large_history(pump, new_phone):
    phone, channel, racp, history, command = await _preamble(pump, new_phone, command=True)
    await get_ready(pump, phone)
    for _ in range(LARGE_HISTORY_TBR_PAIRS):
        await _send_command(
            channel,
            command,
            set_tbr(TBR_RATE, TBR_MINUTES),
            _command_response(SET_TBR_OPCODE),
            "Set TBR Adjustment for history setup",
        )
        await _send_command(
            channel,
            command,
            CANCEL_TBR,
            _command_response(CANCEL_TBR_OPCODE),
            "Cancel TBR Adjustment for history setup",
        )
    count = await _history_count(channel, racp, history)
    assert count >= LARGE_HISTORY_RECORDS, (
        f"setup generated {count} history records, expected at least {LARGE_HISTORY_RECORDS}"
    )
    return phone, channel, racp, history, command, count


def _expected_records(known, operator, minimum):
    if operator == ALL_RECORDS:
        selected = list(known)
    elif operator == GREATER_OR_EQUAL:
        selected = [record for record in known if record.number >= minimum]
    else:
        raise AssertionError(f"unexpected supported operator 0x{operator:02x}")
    return sorted(selected, key=lambda record: record.number)


def _greater_or_equal_minimum(known):
    ordered = sorted(known, key=lambda record: record.number)
    for previous, current, following in zip(ordered, ordered[1:], ordered[2:]):
        if current.number == previous.number + 1:
            return current.number
    raise AssertionError("setup history has no second record of an entry for the Greater-or-equal filter")


def _check_selected_records(expected, known, operator, filter_minimum, lowest, highest):
    if operator == GREATER_OR_EQUAL:
        assert filter_minimum > lowest, "Greater-or-equal filter minimum must lie inside the history"
        assert len(expected) < len(known), "Greater-or-equal filter must exclude earlier records"
        assert expected[0].number == filter_minimum, (
            f"Report Stored Records first record {expected[0].number} does not match inclusive minimum "
            f"{filter_minimum}"
        )
    else:
        assert expected[0].number == lowest, "All-records result does not include the first known record"
    assert expected[-1].number == highest, "result does not include the last known record"


def _verify_report_records(notifications, expected, response):
    success = _response_code(REPORT_RECORDS, SUCCESS)
    assert response == success, (
        f"Report Stored Records response 0x{response.hex()}, expected Success 0x{success.hex()}"
    )
    assert len(notifications) == len(expected), (
        f"Report Stored Records sent {len(notifications)} notifications, expected {len(expected)}"
    )
    actual_raw = [record.raw for record in notifications]
    expected_raw = [record.raw for record in expected]
    assert actual_raw == expected_raw, (
        f"Report Stored Records notifications {[raw.hex() for raw in actual_raw]} do not match "
        f"expected records {[raw.hex() for raw in expected_raw]}"
    )
    numbers = [record.number for record in notifications]
    for previous, current in zip(numbers, numbers[1:]):
        assert current > previous, (
            f"Report Stored Records Sequence Numbers are not strictly increasing: {numbers}"
        )
    for previous, current in zip(numbers, numbers[1:]):
        if current == previous + 1:
            continue
        next_entry_start = (previous // HISTORY_ENTRY_NUMBER_RESERVATION + 1) * HISTORY_ENTRY_NUMBER_RESERVATION
        assert current == next_entry_start, (
            f"Report Stored Records Sequence Number {current} after {previous} is neither consecutive "
            f"nor the next reserved entry start {next_entry_start}"
        )
    for previous, current in zip(numbers, numbers[1:]):
        assert current == previous + 1, (
            f"Report Stored Records Sequence Number {current} after {previous} does not increment by 1"
        )


def _racp_variants(tc):
    return [
        pytest.param(
            operator_name,
            operator,
            filter_name,
            filter_type,
            id=f"{operator_name}__{filter_name}",
            marks=pytest.mark.tc(tc, variant=f"{operator_name}__{filter_name}"),
        )
        for operator_name, operator in OPERATORS
        for filter_name, filter_type in FILTER_TYPES
    ]


RAN_VARIANTS = _racp_variants("IDS/SEN/RAN/BV-01-C")
RAR_VARIANTS = _racp_variants("IDS/SEN/RAR/BV-01-C")


@pytest.mark.virtual_only
@pytest.mark.parametrize(("operator_name", "operator", "filter_name", "filter_type"), RAN_VARIANTS)
async def test_IDS_SEN_RAN_BV_01_C(pump, new_phone, operator_name, operator, filter_name, filter_type):
    """IDS.TS.p1 §4.8 Table 4.21; IDS 1.0.1 §3.9.4.2. Report Number of Stored Records reports the filtered count or error."""
    # setup: preamble, at least five records including a Reference Time event and known numbers
    channel, racp, history, known = await _prepare_known_history(pump, new_phone)
    lowest = min(record.number for record in known)
    highest = max(record.number for record in known)
    filter_minimum = _greater_or_equal_minimum(known) if operator == GREATER_OR_EQUAL else lowest
    request = _filter_request(REPORT_NUMBER, operator, filter_type, minimum=filter_minimum, maximum=highest)
    # procedure: write Report Number of Stored Records with this Table 4.21 combination
    notifications, response = await _request_racp(channel, racp, history, request)
    # verdict
    assert notifications == [], (
        f"Report Number of Stored Records {operator_name}/{filter_name} sent History Data notifications"
    )
    if operator not in (ALL_RECORDS, GREATER_OR_EQUAL):
        expected = _response_code(REPORT_NUMBER, OPERATOR_NOT_SUPPORTED)
        assert response == expected, (
            f"Report Number of Stored Records {operator_name}/{filter_name} response 0x{response.hex()}, "
            f"expected Operator not supported 0x{expected.hex()}"
        )
    elif filter_type != SEQUENCE_FILTER:
        expected = _response_code(REPORT_NUMBER, OPERAND_NOT_SUPPORTED)
        assert response == expected, (
            f"Report Number of Stored Records {operator_name}/{filter_name} response 0x{response.hex()}, "
            f"expected Operand not supported 0x{expected.hex()}"
        )
    else:
        expected_records = _expected_records(known, operator, filter_minimum)
        _check_selected_records(expected_records, known, operator, filter_minimum, lowest, highest)
        expected = bytes([NUMBER_RESPONSE, NULL_OPERATOR]) + len(expected_records).to_bytes(4, "little")
        assert response == expected, (
            f"Report Number of Stored Records {operator_name}/{filter_name} response 0x{response.hex()}, "
            f"expected 0x{expected.hex()} for {len(expected_records)} records"
        )


@pytest.mark.tc("IDS/SEN/RAN/BV-02-C")
async def test_IDS_SEN_RAN_BV_02_C(pump, new_phone):
    """IDS.TS.p1 §4.8; IDS 1.0.1 §3.9.4.2. Report Number of Stored Records returns zero for records beyond the last number."""
    # setup: preamble and known last sequence number
    _, channel, racp, history, _ = await _preamble(pump, new_phone)
    known = await _capture_all_records(channel, racp, history)
    minimum = max((record.number for record in known), default=-1) + 1
    request = bytes([REPORT_NUMBER, GREATER_OR_EQUAL, SEQUENCE_FILTER]) + minimum.to_bytes(4, "little")
    # procedure: request a count for records that do not exist
    notifications, response = await _request_racp(channel, racp, history, request)
    # verdict
    assert notifications == [], "Report Number of Stored Records sent History Data notifications"
    expected = bytes([NUMBER_RESPONSE, NULL_OPERATOR]) + (0).to_bytes(4, "little")
    assert response == expected, (
        f"Report Number of Stored Records response 0x{response.hex()}, expected 0x{expected.hex()}"
    )


@pytest.mark.virtual_only
@pytest.mark.parametrize(("operator_name", "operator", "filter_name", "filter_type"), RAR_VARIANTS)
async def test_IDS_SEN_RAR_BV_01_C(pump, new_phone, operator_name, operator, filter_name, filter_type):
    """IDS.TS.p1 §4.8 Table 4.21; IDS 1.0.1 §3.9.4.4. Report Stored Records sends matching records oldest first or the error."""
    # setup: preamble, at least five records including a Reference Time event and known numbers
    channel, racp, history, known = await _prepare_known_history(pump, new_phone)
    lowest = min(record.number for record in known)
    highest = max(record.number for record in known)
    filter_minimum = _greater_or_equal_minimum(known) if operator == GREATER_OR_EQUAL else lowest
    request = _filter_request(REPORT_RECORDS, operator, filter_type, minimum=filter_minimum, maximum=highest)
    # procedure: write Report Stored Records with this Table 4.21 combination
    notifications, response = await _request_racp(channel, racp, history, request)
    # verdict
    if operator not in (ALL_RECORDS, GREATER_OR_EQUAL):
        assert notifications == [], (
            f"Report Stored Records {operator_name}/{filter_name} sent notifications on an operator error"
        )
        expected = _response_code(REPORT_RECORDS, OPERATOR_NOT_SUPPORTED)
        assert response == expected, (
            f"Report Stored Records {operator_name}/{filter_name} response 0x{response.hex()}, "
            f"expected Operator not supported 0x{expected.hex()}"
        )
    elif filter_type != SEQUENCE_FILTER:
        assert notifications == [], (
            f"Report Stored Records {operator_name}/{filter_name} sent notifications on an operand error"
        )
        expected = _response_code(REPORT_RECORDS, OPERAND_NOT_SUPPORTED)
        assert response == expected, (
            f"Report Stored Records {operator_name}/{filter_name} response 0x{response.hex()}, "
            f"expected Operand not supported 0x{expected.hex()}"
        )
    else:
        expected_records = _expected_records(known, operator, filter_minimum)
        _check_selected_records(expected_records, known, operator, filter_minimum, lowest, highest)
        _verify_report_records(notifications, expected_records, response)


@pytest.mark.virtual_only
@pytest.mark.tc("IDS/SEN/RAA/BV-01-C")
async def test_IDS_SEN_RAA_BV_01_C(pump, new_phone):
    """IDS.TS.p1 §4.8; IDS 1.0.1 §3.9.4.5. Abort Operation stops an active Report Stored Records transfer with Success."""
    # setup: preamble and enough records to keep an export active
    _, channel, racp, history, _, count = await _prepare_large_history(pump, new_phone)
    assert count >= LARGE_HISTORY_RECORDS
    await write_characteristic_value(
        channel, racp.declaration.value_handle, bytes([REPORT_RECORDS, ALL_RECORDS, SEQUENCE_FILTER])
    )
    received = 0
    while received == 0:
        kind, handle, value = await channel.next_event(timeout=EVENT_TIMEOUT)
        if kind == "notification":
            assert handle == history.declaration.value_handle, (
                f"IDD History Data notification on handle 0x{handle:04x}, "
                f"expected 0x{history.declaration.value_handle:04x}"
            )
            _parse_history_record(value)
            received += 1
        else:
            assert False, (
                f"expected IDD History Data notification before Abort Operation, got {kind} "
                f"on handle 0x{handle:04x} value 0x{value.hex()}"
            )
    # procedure: write Abort Operation with Null operator and no operand during the transfer
    await write_characteristic_value(channel, racp.declaration.value_handle, bytes([ABORT, NULL_OPERATOR]))
    abort_response = None
    while abort_response is None:
        kind, handle, value = await channel.next_event(timeout=EVENT_TIMEOUT)
        if kind == "notification":
            assert handle == history.declaration.value_handle, (
                f"IDD History Data notification on handle 0x{handle:04x}, "
                f"expected 0x{history.declaration.value_handle:04x}"
            )
            _parse_history_record(value)
            received += 1
        else:
            assert kind == "indication" and handle == racp.declaration.value_handle, (
                f"expected RACP Abort response indication, got {kind} "
                f"on handle 0x{handle:04x} value 0x{value.hex()}"
            )
            abort_response = value
    # verdict: some but not all notifications, Success response, then notifications stop
    expected = _response_code(ABORT, SUCCESS)
    assert abort_response == expected, (
        f"Abort Operation response 0x{abort_response.hex()}, expected 0x{expected.hex()}"
    )
    assert 0 < received < count, (
        f"Abort Operation received {received} notifications, expected some but not all of {count}"
    )
    try:
        extra = await channel.next_event(timeout=STOPPED_NOTIFICATION_WAIT)
    except asyncio.TimeoutError:
        extra = None
    assert extra is None, f"IDD History Data notification continued after Abort Operation: {extra!r}"


@pytest.mark.tc("IDS/SEN/RAE/BI-01-C")
async def test_IDS_SEN_RAE_BI_01_C(pump, new_phone):
    """IDS.TS.p1 §4.8.1; IDS 1.0.1 §3.9.4.4. Report Stored Records returns No Records Found for records beyond the last number."""
    # setup: preamble and known last sequence number
    _, channel, racp, history, _ = await _preamble(pump, new_phone)
    known = await _capture_all_records(channel, racp, history)
    minimum = max((record.number for record in known), default=-1) + 1
    request = bytes([REPORT_RECORDS, GREATER_OR_EQUAL, SEQUENCE_FILTER]) + minimum.to_bytes(4, "little")
    # procedure: request records that do not exist
    notifications, response = await _request_racp(channel, racp, history, request)
    # verdict
    assert notifications == [], "Report Stored Records sent notifications for nonexistent records"
    expected = _response_code(REPORT_RECORDS, NO_RECORDS_FOUND)
    assert response == expected, (
        f"Report Stored Records response 0x{response.hex()}, expected No Records Found 0x{expected.hex()}"
    )


@pytest.mark.tc("IDS/SEN/RAE/BI-02-C")
async def test_IDS_SEN_RAE_BI_02_C(pump, new_phone):
    """IDS.TS.p1 §4.8.1; IDS 1.0.1 §3.9.4.6. Report Stored Records requires the History Data CCCD for notifications."""
    # setup: preamble
    _, channel, racp, history, _ = await _preamble(pump, new_phone)
    # procedure step 1: reset the History Data CCCD to zero
    history_cccd = cccd_handle(history)
    await write_characteristic_value(channel, history_cccd, b"\x00\x00")
    disabled = await read_attribute(channel, history_cccd)
    assert disabled == b"\x00\x00", f"History Data CCCD 0x{disabled.hex()}, expected 0x0000"
    # procedure steps 2-3: write Report Stored Records with notifications disabled
    request = bytes([REPORT_RECORDS, ALL_RECORDS, SEQUENCE_FILTER])
    raw = await channel.request(att.ATT_Write_Request(racp.declaration.value_handle, request))
    # verdict
    code = _att_error_code(
        raw,
        0x12,
        racp.declaration.value_handle,
        "Report Stored Records with History Data CCCD disabled",
    )
    assert code == 0xFD, (
        f"Report Stored Records with History Data CCCD disabled returned error code 0x{code:02x}, "
        "expected Client Characteristic Configuration Descriptor Improperly Configured 0xfd"
    )


@pytest.mark.tc("IDS/SEN/RAE/BI-03-C")
async def test_IDS_SEN_RAE_BI_03_C(pump, new_phone):
    """IDS.TS.p1 §4.8.1; IDS 1.0.1 §3.9.4.6. An RFU filter type returns Operand not supported."""
    # setup: preamble
    _, channel, racp, history, _ = await _preamble(pump, new_phone)
    # A valid uint32 minimum is at least the lowest stored sequence number; the RFU filter type is rejected first.
    request = bytes([REPORT_RECORDS, GREATER_OR_EQUAL, RFU_HAMMING_VALUE]) + (0xFFFFFFFF).to_bytes(4, "little")
    # procedure
    notifications, response = await _request_racp(channel, racp, history, request)
    # verdict
    assert notifications == [], "Report Stored Records sent notifications for an RFU filter type"
    expected = _response_code(REPORT_RECORDS, OPERAND_NOT_SUPPORTED)
    assert response == expected, (
        f"Report Stored Records RFU filter type response 0x{response.hex()}, "
        f"expected Operand not supported 0x{expected.hex()}"
    )


@pytest.mark.virtual_only
@pytest.mark.tc("IDS/SEN/RAE/BI-04-C")
async def test_IDS_SEN_RAE_BI_04_C(pump, new_phone):
    """IDS.TS.p1 §4.8.1; IDS 1.0.1 §3.9.4.6. A second RACP request during an export returns Procedure Already in Progress."""
    # setup: preamble and approximately one hundred records
    _, channel, racp, history, _, count = await _prepare_large_history(pump, new_phone)
    assert count >= LARGE_HISTORY_RECORDS
    request = bytes([REPORT_RECORDS, ALL_RECORDS, SEQUENCE_FILTER])
    _drain(channel)
    # procedure steps 1-2: start Report Stored Records and wait until History Data starts
    await write_characteristic_value(channel, racp.declaration.value_handle, request)
    while True:
        kind, handle, value = await channel.next_event(timeout=EVENT_TIMEOUT)
        if kind == "notification":
            assert handle == history.declaration.value_handle, (
                f"IDD History Data notification on handle 0x{handle:04x}, "
                f"expected 0x{history.declaration.value_handle:04x}"
            )
            _parse_history_record(value)
            break
        assert False, (
            f"expected IDD History Data notification after Report Stored Records, got {kind} "
            f"on handle 0x{handle:04x} value 0x{value.hex()}"
        )
    # procedure steps 3-4: repeat the same procedure before the export completes
    raw = await channel.request(att.ATT_Write_Request(racp.declaration.value_handle, request))
    # verdict
    code = _att_error_code(
        raw,
        0x12,
        racp.declaration.value_handle,
        "second Report Stored Records write during export",
    )
    assert code == 0xFE, (
        f"second Report Stored Records write returned error code 0x{code:02x}, "
        "expected Procedure Already in Progress 0xfe"
    )


@pytest.mark.tc("IDS/SEN/RAE/BI-05-C")
async def test_IDS_SEN_RAE_BI_05_C(pump, new_phone):
    """IDS.TS.p1 §4.8.1; IDS 1.0.1 §3.9.4.6. An RFU operator returns Operator not supported."""
    # setup: preamble
    _, channel, racp, history, _ = await _preamble(pump, new_phone)
    request = bytes([REPORT_RECORDS, RFU_HAMMING_VALUE, SEQUENCE_FILTER])
    # procedure
    notifications, response = await _request_racp(channel, racp, history, request)
    # verdict
    assert notifications == [], "Report Stored Records sent notifications for an RFU operator"
    expected = _response_code(REPORT_RECORDS, OPERATOR_NOT_SUPPORTED)
    assert response == expected, (
        f"Report Stored Records RFU operator response 0x{response.hex()}, "
        f"expected Operator not supported 0x{expected.hex()}"
    )


@pytest.mark.tc("IDS/SEN/RAE/BI-06-C")
async def test_IDS_SEN_RAE_BI_06_C(pump, new_phone):
    """IDS.TS.p1 §4.8.1; IDS 1.0.1 §3.9.4.6. A Null operator on Report Stored Records returns Invalid Operator."""
    # setup: preamble
    _, channel, racp, history, _ = await _preamble(pump, new_phone)
    request = bytes([REPORT_RECORDS, NULL_OPERATOR, SEQUENCE_FILTER])
    # procedure
    notifications, response = await _request_racp(channel, racp, history, request)
    # verdict
    assert notifications == [], "Report Stored Records sent notifications for a Null operator"
    expected = _response_code(REPORT_RECORDS, INVALID_OPERATOR)
    assert response == expected, (
        f"Report Stored Records Null operator response 0x{response.hex()}, "
        f"expected Invalid Operator 0x{expected.hex()}"
    )


async def test_racp_sequence_verdict_rejects_duplicates_and_unrelated_jumps():
    def history_records(numbers):
        return [
            _parse_history_record(bytes([0x0F, 0x00]) + number.to_bytes(4, "little") + b"\x00\x00")
            for number in numbers
        ]

    records = history_records((4, 5))
    _verify_report_records(records, records, _response_code(REPORT_RECORDS, SUCCESS))
    gapped = history_records((4, 8, 9, 12, 13))
    with pytest.raises(AssertionError, match="Sequence Number 8 after 4 does not increment by 1"):
        _verify_report_records(gapped, gapped, _response_code(REPORT_RECORDS, SUCCESS))
    for numbers in ((4, 4, 9, 12, 13), (4, 8, 9, 12, 12)):
        duplicates = history_records(numbers)
        with pytest.raises(AssertionError, match="not strictly increasing") as error:
            _verify_report_records(duplicates, duplicates, _response_code(REPORT_RECORDS, SUCCESS))
        assert "does not increment by 1" not in str(error.value)
    jump = history_records((4, 400))
    with pytest.raises(AssertionError, match="neither consecutive nor the next reserved entry start 8") as error:
        _verify_report_records(jump, jump, _response_code(REPORT_RECORDS, SUCCESS))
    assert "does not increment by 1" not in str(error.value)

async def _command_request(channel, command, request, message):
    await write_characteristic_value(channel, command.declaration.value_handle, request)
    kind, handle, value = await channel.next_event(timeout=EVENT_TIMEOUT)
    assert kind == "indication" and handle == command.declaration.value_handle, (
        f"{message}: got {kind} on handle 0x{handle:04x} value 0x{value.hex()}"
    )
    return value


def _bolus_request(amount):
    return (
        _op(SET_BOLUS_OPCODE)
        + bytes([0x04, FAST_BOLUS])
        + units(amount)
        + units(0)
        + le16(0)
        + bytes([COMMANDED_BOLUS])
    )


def _profile_write_request(rate):
    return _op(WRITE_BASAL_PROFILE_OPCODE) + bytes([1, 1, 1]) + le16(1440) + units(rate)


def _tbr_adjustment_request(rate, minutes, change=False):
    return _op(SET_TBR_OPCODE) + bytes([0x04 if change else 0x00, 0x33]) + units(rate) + le16(minutes)


def _parse_reference_time_epoch(record):
    data = record.raw[8:]
    assert len(data) == 10, f"Reference Time event data is {len(data)} octets, expected 10"
    year = int.from_bytes(data[1:3], "little")
    month, day, hour, minute, second = data[3:8]
    assert 1 <= month <= 12 and 1 <= day <= 31 and hour < 24 and minute < 60 and second < 60, (
        f"Reference Time event has an invalid date/time: {data.hex()}"
    )
    return calendar.timegm((year, month, day, hour, minute, second, 0, 0, 0))


def _history_timestamps(notifications):
    current_reference = None
    timestamps = []
    for record in notifications:
        if record.event_type == REFERENCE_TIME_EVENT:
            current_reference = _parse_reference_time_epoch(record)
        assert current_reference is not None, (
            f"History Data record type 0x{record.event_type:04x} arrived before a Reference Time record"
        )
        timestamps.append(current_reference + record.relative_offset)
    return timestamps


def _verify_history_sequence(notifications):
    numbers = [record.number for record in notifications]
    for previous, current in zip(numbers, numbers[1:]):
        assert current > previous, f"History Data Sequence Numbers are not strictly increasing: {numbers}"
    for previous, current in zip(numbers, numbers[1:]):
        if current == previous + 1:
            continue
        next_entry_start = (previous // HISTORY_ENTRY_NUMBER_RESERVATION + 1) * HISTORY_ENTRY_NUMBER_RESERVATION
        assert current == next_entry_start, (
            f"History Data Sequence Number {current} after {previous} is neither consecutive "
            f"nor the next reserved entry start {next_entry_start}"
        )
    for previous, current in zip(numbers, numbers[1:]):
        assert current == previous + 1, (
            f"History Data Sequence Number {current} after {previous} does not increment by 1"
        )


def _verify_event_group(notifications, expected_types, label):
    group = None
    for start in range(len(notifications) - len(expected_types) + 1):
        candidate = notifications[start : start + len(expected_types)]
        if [record.event_type for record in candidate] == list(expected_types):
            group = candidate
            break
    assert group is not None, (
        f"{label}: IDD History Data notifications {[hex(record.event_type) for record in notifications]} "
        f"do not contain expected event types {[hex(event_type) for event_type in expected_types]}"
    )
    offsets = [record.relative_offset for record in group]
    assert all(offset == offsets[0] for offset in offsets[1:]), (
        f"{label}: group Relative Offset fields {offsets} are not equal"
    )
    numbers = [record.number for record in group]
    for previous, current in zip(numbers, numbers[1:]):
        assert current == previous + 1, f"{label}: group Sequence Numbers {numbers} do not increment by 1"
    return group


async def _pattern_report(channel, racp, history, minimum):
    request = bytes([REPORT_RECORDS, GREATER_OR_EQUAL, SEQUENCE_FILTER]) + minimum.to_bytes(4, "little")
    notifications, response = await _request_racp(channel, racp, history, request)
    expected = _response_code(REPORT_RECORDS, SUCCESS)
    assert response == expected, (
        f"Report Stored Records from sequence {minimum} response 0x{response.hex()}, "
        f"expected Success 0x{expected.hex()}"
    )
    return notifications


async def _pump_operational(pump):
    match = await pump.command("ib status", r"Pump status: therapy=\d+, operational=(\d+)")
    return int(match.group(1))


async def _pump_time(pump):
    match = await pump.command("ib time", r"Time: (\d+)")
    return int(match.group(1))


async def _bolus_completed(pump):
    match = await pump.command(
        "ib status",
        r"Last bolus: delivered=([0-9.]+) / ([0-9.]+) U, completed=(true|false)",
    )
    return match.group(3) == "true"


async def _wait_for_priming_done(pump):
    await pump.command("ib dispatch PrimeRequest", r"Dispatched PrimeRequest")
    await wait_until(lambda: _pump_operational(pump), OPERATIONAL_PRIMING, timeout=2)
    await wait_until(lambda: _pump_operational(pump), OPERATIONAL_READY, timeout=15)


@pytest.mark.virtual_only
@pytest.mark.tc("IDS/SEN/HDE/BV-01-C")
async def test_IDS_SEN_HDE_BV_01_C(pump, new_phone):
    """IDS.TS.p1 §4.9; IDS 1.0.1 §3.10.4.2. History Data events are chronological and increment Sequence Number by 1."""
    # setup: RACP preamble and ready pump
    phone, channel, racp, history, command = await _preamble(pump, new_phone, command=True)
    await get_ready(pump, phone)
    # procedure step 1: Set TBR Adjustment produces a supported action with three notifications
    await _send_command(
        channel,
        command,
        _tbr_adjustment_request(TBR_RATE, TBR_MINUTES),
        _command_response(SET_TBR_OPCODE),
        "Set TBR Adjustment for HDE/BV-01-C",
    )
    # procedure step 2: Report Stored Records using All Records and Sequence Number filter
    notifications, response = await _request_racp(
        channel, racp, history, bytes([REPORT_RECORDS, ALL_RECORDS, SEQUENCE_FILTER])
    )
    # verdict
    expected = _response_code(REPORT_RECORDS, SUCCESS)
    assert response == expected, (
        f"Report Stored Records response 0x{response.hex()}, expected Success 0x{expected.hex()}"
    )
    assert len(notifications) >= 3, (
        f"Report Stored Records sent {len(notifications)} notifications, expected at least 3"
    )
    group = _verify_event_group(
        notifications,
        [TBR_STARTED_EVENT, BASAL_RATE_CHANGED_EVENT],
        "HDE/BV-01-C action",
    )
    action_start = notifications.index(group[0])
    assert action_start >= 1 and notifications[action_start - 1].event_type == REFERENCE_TIME_EVENT, (
        "HDE/BV-01-C action group is missing its preceding Reference Time notification"
    )
    assert notifications[action_start - 1].number + 1 == group[0].number, (
        "HDE/BV-01-C action Reference Time and event Sequence Numbers are not consecutive"
    )
    timestamps = _history_timestamps(notifications)
    assert all(later >= earlier for earlier, later in zip(timestamps, timestamps[1:])), (
        f"History Data notifications are not in chronological order: {timestamps}"
    )
    _verify_history_sequence(notifications)


@pytest.mark.virtual_only
@pytest.mark.tc("IDS/SEN/HDE/BV-02-C")
async def test_IDS_SEN_HDE_BV_02_C(pump, new_phone):
    """IDS.TS.p1 §4.9 Table 4.22; IDS 1.0.1 §3.10.1/§3.10.4. Supported History Data event patterns group and advance sequence."""
    # setup: RACP preamble, ready pump and baseline of records present at boot
    phone, channel, racp, history, command = await _preamble(pump, new_phone, command=True)
    await get_ready(pump, phone)
    baseline = await _capture_all_records(channel, racp, history)
    # The fresh pump logs its first Reference Time before a phone can connect, and deletion is unsupported.
    # Capture that baseline once, then filter every pattern from the next sequence number.
    next_minimum = max((record.number for record in baseline), default=-1) + 1
    pattern_failure = None

    def verify_step(step_id, notifications, expected_types):
        nonlocal next_minimum
        record_step(step_id)
        _verify_event_group(notifications, expected_types, step_id)
        next_minimum = max(record.number for record in notifications) + 1

    # pattern 1: Reference Time
    await set_time_zone(pump, "60")
    notifications = await _pattern_report(channel, racp, history, next_minimum)
    verify_step("pattern_01_reference_time", notifications, [REFERENCE_TIME_EVENT])

    # pattern 4: Bolus Programmed Part 1 of 2 and Part 2 of 2
    response = await _command_request(
        channel, command, _bolus_request(BOLUS_AMOUNT), "Set Bolus for pattern 4"
    )
    assert response[:2] == _op(SET_BOLUS_RESPONSE) and len(response) == 4, (
        f"Set Bolus response 0x{response.hex()}, expected Set Bolus Response 0x{SET_BOLUS_RESPONSE:04x} "
        "with a Bolus ID"
    )
    notifications = await _pattern_report(channel, racp, history, next_minimum)
    verify_step(
        "pattern_04_bolus_programmed",
        notifications,
        [BOLUS_PROGRAMMED_1, BOLUS_PROGRAMMED_2],
    )

    # pattern 5: Bolus Delivered Part 1 of 2 and Part 2 of 2
    await wait_until(lambda: _bolus_completed(pump), True, timeout=10)
    notifications = await _pattern_report(channel, racp, history, next_minimum)
    verify_step(
        "pattern_05_bolus_delivered",
        notifications,
        [BOLUS_DELIVERED_1, BOLUS_DELIVERED_2],
    )

    # pattern 6: Delivered Basal Rate Changed
    await _send_command(
        channel,
        command,
        _profile_write_request(PROFILE_RATE),
        _op(WRITE_BASAL_PROFILE_RESPONSE) + bytes([1, 1, 1]),
        "Write Basal Profile for pattern 6",
    )
    notifications = await _pattern_report(channel, racp, history, next_minimum)
    verify_step(
        "pattern_06_delivered_basal_rate_changed",
        notifications,
        [BASAL_RATE_CHANGED_EVENT],
    )

    # pattern 7: TBR Adjustment Started and Delivered Basal Rate Changed
    await _send_command(
        channel,
        command,
        _tbr_adjustment_request(TBR_RATE, TBR_MINUTES),
        _command_response(SET_TBR_OPCODE),
        "Set TBR Adjustment for pattern 7",
    )
    notifications = await _pattern_report(channel, racp, history, next_minimum)
    verify_step(
        "pattern_07_tbr_adjustment_started",
        notifications,
        [TBR_STARTED_EVENT, BASAL_RATE_CHANGED_EVENT],
    )

    # pattern 8: TBR Adjustment Ended and Delivered Basal Rate Changed
    await _send_command(
        channel,
        command,
        _op(CANCEL_TBR_OPCODE),
        _command_response(CANCEL_TBR_OPCODE),
        "Cancel TBR Adjustment for pattern 8",
    )
    notifications = await _pattern_report(channel, racp, history, next_minimum)
    verify_step(
        "pattern_08_tbr_adjustment_ended",
        notifications,
        [TBR_ENDED_EVENT, BASAL_RATE_CHANGED_EVENT],
    )

    # pattern 9: TBR Adjustment Changed and Delivered Basal Rate Changed
    await _send_command(
        channel,
        command,
        _tbr_adjustment_request(TBR_RATE, TBR_MINUTES),
        _command_response(SET_TBR_OPCODE),
        "Set TBR setup for pattern 9",
    )
    await _send_command(
        channel,
        command,
        _tbr_adjustment_request(0.7, TBR_MINUTES, change=True),
        _command_response(SET_TBR_OPCODE),
        "Change TBR Adjustment for pattern 9",
    )
    notifications = await _pattern_report(channel, racp, history, next_minimum)
    verify_step(
        "pattern_09_tbr_adjustment_changed",
        notifications,
        [TBR_CHANGED_EVENT, BASAL_RATE_CHANGED_EVENT],
    )
    await _send_command(
        channel,
        command,
        _op(CANCEL_TBR_OPCODE),
        _command_response(CANCEL_TBR_OPCODE),
        "Cancel TBR cleanup before pattern 11",
    )

    # pattern 11: Basal Rate Profile Template Time Block Changed
    await _send_command(
        channel,
        command,
        _profile_write_request(PROFILE_CHANGED_RATE),
        _op(WRITE_BASAL_PROFILE_RESPONSE) + bytes([1, 1, 1]),
        "Write Basal Profile for pattern 11",
    )
    notifications = await _pattern_report(channel, racp, history, next_minimum)
    record_step("pattern_11_basal_rate_profile_time_block_changed")
    if not any(record.event_type == BASAL_PROFILE_TIME_BLOCK_CHANGED_EVENT for record in notifications):
        pattern_failure = (
            "Basal Rate Profile Template Time Block Changed event 0x00f0 was not exported for pattern 11"
        )
    if notifications:
        next_minimum = max(record.number for record in notifications) + 1

    # pattern 12: Total Daily Insulin Delivery
    target = (await _pump_time(pump)) + 2 * 86400 + 60
    since = pump.mark()
    await pump.command(f"ib dispatch SetClock {target}", r"Dispatched SetClock")
    await pump.wait_log(r"Annunciation 0x0359 raised", since, timeout=5)
    await pump.command("ib dispatch ClockJumpAcknowledge", r"Dispatched ClockJumpAcknowledge")
    await pump.wait_log(r"Annunciation 0x0359 cleared", since, timeout=5)
    notifications = await _pattern_report(channel, racp, history, next_minimum)
    verify_step(
        "pattern_12_total_daily_insulin_delivery",
        notifications,
        [TOTAL_DAILY_INSULIN_EVENT],
    )

    # pattern 13: Therapy Control State Changed
    await _send_command(
        channel,
        command,
        _op(SET_THERAPY_CONTROL_STATE_OPCODE) + bytes([STOP_THERAPY_STATE]),
        _command_response(SET_THERAPY_CONTROL_STATE_OPCODE),
        "Stop therapy for pattern 13",
    )
    await wait_until(lambda: read_therapy(phone), STOP, timeout=5)
    notifications = await _pattern_report(channel, racp, history, next_minimum)
    verify_step(
        "pattern_13_therapy_control_state_changed",
        notifications,
        [THERAPY_STATE_CHANGED_EVENT],
    )

    # pattern 16: Annunciation Status Changed Part 1 of 2 and Part 2 of 2
    await raise_alarm(pump, OCCLUSION_ALARM)
    notifications = await _pattern_report(channel, racp, history, next_minimum)
    verify_step(
        "pattern_16_annunciation_status_changed",
        notifications,
        [ANNUNCIATION_STATUS_CHANGED_1, ANNUNCIATION_STATUS_CHANGED_2],
    )

    # pattern 21: Priming Done
    await _wait_for_priming_done(pump)
    notifications = await _pattern_report(channel, racp, history, next_minimum)
    verify_step("pattern_21_priming_done", notifications, [PRIMING_DONE_EVENT])

    assert pattern_failure is None, pattern_failure
