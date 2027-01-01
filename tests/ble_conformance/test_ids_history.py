"""Insulin Delivery Service Record Access Control Point conformance tests from IDS.TS.p1 §4.8."""

import asyncio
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
    get_ready,
    paired_phone,
    set_tbr,
)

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
