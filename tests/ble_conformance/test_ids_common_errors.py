"""Insulin Delivery Service general error handling conformance tests from IDS.TS.p1 §4.10."""

import struct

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
    IDD_COMMAND_DATA,
    IDD_HISTORY_DATA,
    IDD_RECORD_ACCESS,
    INSULIN_DELIVERY_SERVICE,
)
from ble_common.steps import CANCEL_TBR, get_ready, paired_phone, set_tbr

pytestmark = pytest.mark.asyncio

COMMAND_RESPONSE = 0x0F55
COMMAND_SUCCESS = 0x0F
READ_BASAL_PROFILE = 0x0FAA
SET_TBR_OPCODE = 0x0FFF
CANCEL_TBR_OPCODE = 0x1111
SET_THERAPY_CONTROL_STATE = 0x0F5A
RUN_THERAPY = 0x55

RACP_RESPONSE_CODE = 0x0F
RACP_REPORT_RECORDS = 0x33
RACP_ALL_RECORDS = 0x33
RACP_REPORT_NUMBER = 0x5A
RACP_NUMBER_RESPONSE = 0x66
RACP_SEQUENCE_FILTER = 0x0F
RACP_NULL_OPERATOR = 0x0F
RACP_SUCCESS = 0xF0
RACP_INVALID_OPERAND = 0x05

REFERENCE_TIME_EVENT = 0x000F
TBR_RATE = 0.5
TBR_MINUTES = 30
LARGE_HISTORY_RECORDS = 100
LARGE_HISTORY_TBR_PAIRS = 17
EVENT_TIMEOUT = 10


def _op(code):
    return struct.pack("<H", code)


def _command_response(opcode, code=COMMAND_SUCCESS):
    return _op(COMMAND_RESPONSE) + _op(opcode) + bytes([code])


def _racp_response(opcode, code):
    return bytes([RACP_RESPONSE_CODE, RACP_NULL_OPERATOR, opcode, code])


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


async def _configure(channel, located, value, label):
    disabled, enabled = await configure_cccd(channel, located, value)
    assert disabled == b"\x00\x00", f"{label} disabled CCCD 0x{disabled.hex()}, expected 0x0000"
    assert enabled == value, f"{label} enabled CCCD 0x{enabled.hex()}, expected 0x{value.hex()}"


async def _command_preamble(pump, new_phone):
    phone = await paired_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    command = await find_single_characteristic(channel, INSULIN_DELIVERY_SERVICE, IDD_COMMAND)
    data = await find_single_characteristic(channel, INSULIN_DELIVERY_SERVICE, IDD_COMMAND_DATA)
    await _configure(channel, command, b"\x02\x00", "Command CP")
    await _configure(channel, data, b"\x01\x00", "Command Data")
    return phone, channel, command, data


async def _configure_racp(channel):
    racp = await find_single_characteristic(channel, INSULIN_DELIVERY_SERVICE, IDD_RECORD_ACCESS)
    history = await find_single_characteristic(channel, INSULIN_DELIVERY_SERVICE, IDD_HISTORY_DATA)
    await _configure(channel, racp, b"\x02\x00", "RACP")
    await _configure(channel, history, b"\x01\x00", "History Data")
    return racp, history


async def _send_command(channel, command, request, expected, message):
    await write_characteristic_value(channel, command.declaration.value_handle, request)
    kind, handle, value = await channel.next_event(timeout=EVENT_TIMEOUT)
    assert kind == "indication" and handle == command.declaration.value_handle, (
        f"{message}: got {kind} on handle 0x{handle:04x} value 0x{value.hex()}"
    )
    assert value == expected, f"{message}: response 0x{value.hex()}, expected 0x{expected.hex()}"


async def _collect_racp_response(channel, racp, history, request):
    _drain(channel)
    await write_characteristic_value(channel, racp.declaration.value_handle, request)
    notifications = []
    while True:
        kind, handle, value = await channel.next_event(timeout=EVENT_TIMEOUT)
        if kind == "notification":
            assert handle == history.declaration.value_handle, (
                f"IDD History Data notification on handle 0x{handle:04x}, "
                f"expected 0x{history.declaration.value_handle:04x}"
            )
            assert len(value) >= 8, f"IDD History Data notification is {len(value)} octets, expected at least 8"
            notifications.append(value)
            continue
        assert kind == "indication" and handle == racp.declaration.value_handle, (
            f"expected RACP indication, got {kind} on handle 0x{handle:04x} value 0x{value.hex()}"
        )
        return notifications, value


@pytest.mark.tc("IDS/SEN/CBE/BI-01-C")
async def test_IDS_SEN_CBE_BI_01_C(pump, new_phone):
    """IDS.TS.p1 §4.10; IDS 1.0.1 §3.11.4. A Command CP procedure with both CCCDs cleared returns ATT 0xFD."""
    # setup: Command Control Point preamble
    _, channel, command, data = await _command_preamble(pump, new_phone)
    # procedure step 1: reset both Command CP and Command Data CCCDs to zero
    command_cccd = cccd_handle(command)
    data_cccd = cccd_handle(data)
    await write_characteristic_value(channel, command_cccd, b"\x00\x00")
    await write_characteristic_value(channel, data_cccd, b"\x00\x00")
    for handle, label in ((command_cccd, "Command CP"), (data_cccd, "Command Data")):
        value = await read_attribute(channel, handle)
        assert value == b"\x00\x00", f"{label} CCCD 0x{value.hex()}, expected 0x0000"
    # procedure step 2: write Read Basal Rate Profile Template with template number 1
    request = _op(READ_BASAL_PROFILE) + bytes([1])
    raw = await channel.request(att.ATT_Write_Request(command.declaration.value_handle, request))
    # verdict
    code = _att_error_code(
        raw,
        0x12,
        command.declaration.value_handle,
        "Read Basal Profile with Command CP and Command Data CCCDs disabled",
    )
    assert code == 0xFD, (
        f"Read Basal Profile with Command CP and Command Data CCCDs disabled returned error code "
        f"0x{code:02x}, expected Client Characteristic Configuration Descriptor Improperly Configured 0xfd"
    )


@pytest.mark.virtual_only
@pytest.mark.tc("IDS/SEN/CBE/BI-02-C")
async def test_IDS_SEN_CBE_BI_02_C(pump, new_phone):
    """IDS.TS.p1 §4.10; IDS 1.0.1 §3.11.4. All Records with an unexpected filter parameter returns Invalid Operand."""
    # setup: RACP preamble and at least three records including a Reference Time event
    phone = await paired_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    racp, history = await _configure_racp(channel)
    await get_ready(pump, phone)
    known, response = await _collect_racp_response(
        channel, racp, history, bytes([RACP_REPORT_RECORDS, RACP_ALL_RECORDS, RACP_SEQUENCE_FILTER])
    )
    success = _racp_response(RACP_REPORT_RECORDS, RACP_SUCCESS)
    assert response == success, (
        f"setup Report Stored Records response 0x{response.hex()}, expected 0x{success.hex()}"
    )
    assert len(known) >= 3, f"setup history has {len(known)} records, expected at least 3"
    event_types = [int.from_bytes(value[:2], "little") for value in known]
    assert REFERENCE_TIME_EVENT in event_types, "setup history has no Reference Time event"
    # procedure: All Records with a Sequence Number filter type and an unexpected filter parameter
    request = bytes([RACP_REPORT_RECORDS, RACP_ALL_RECORDS, RACP_SEQUENCE_FILTER]) + (1).to_bytes(4, "little")
    notifications, response = await _collect_racp_response(channel, racp, history, request)
    # verdict
    assert notifications == [], "Report Stored Records sent notifications for an invalid operand structure"
    expected = _racp_response(RACP_REPORT_RECORDS, RACP_INVALID_OPERAND)
    assert response == expected, (
        f"Report Stored Records invalid operand response 0x{response.hex()}, "
        f"expected Invalid Operand 0x{expected.hex()}"
    )


@pytest.mark.virtual_only
@pytest.mark.tc("IDS/SEN/CBE/BI-03-C")
async def test_IDS_SEN_CBE_BI_03_C(pump, new_phone):
    """IDS.TS.p1 §4.10; IDS 1.0.1 §3.9.4.6 and §3.11.1. A mandatory Command CP write during an export returns ATT 0xFE."""
    # setup: Command and RACP preambles and about one hundred stored records
    phone, channel, command, _ = await _command_preamble(pump, new_phone)
    racp, history = await _configure_racp(channel)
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
    notifications, response = await _collect_racp_response(
        channel, racp, history, bytes([RACP_REPORT_NUMBER, RACP_ALL_RECORDS, RACP_SEQUENCE_FILTER])
    )
    assert notifications == [], "Report Number of Stored Records sent History Data notifications"
    assert len(response) == 6 and response[:2] == bytes([RACP_NUMBER_RESPONSE, RACP_NULL_OPERATOR]), (
        f"Number of Stored Records response 0x{response.hex()} has an invalid format"
    )
    count = int.from_bytes(response[2:6], "little")
    assert count >= LARGE_HISTORY_RECORDS, (
        f"setup generated {count} history records, expected at least {LARGE_HISTORY_RECORDS}"
    )
    # procedure steps 1-2: start Report Stored Records for all records
    request = bytes([RACP_REPORT_RECORDS, RACP_ALL_RECORDS, RACP_SEQUENCE_FILTER])
    _drain(channel)
    await write_characteristic_value(channel, racp.declaration.value_handle, request)
    while True:
        kind, handle, value = await channel.next_event(timeout=EVENT_TIMEOUT)
        if kind == "notification":
            assert handle == history.declaration.value_handle, (
                f"IDD History Data notification on handle 0x{handle:04x}, "
                f"expected 0x{history.declaration.value_handle:04x}"
            )
            assert len(value) >= 8, f"IDD History Data notification is {len(value)} octets, expected at least 8"
            break
        assert False, (
            f"expected IDD History Data notification after Report Stored Records, got {kind} "
            f"on handle 0x{handle:04x} value 0x{value.hex()}"
        )
    # procedure step 3: write the mandatory Set Therapy Control State Run Op Code before the export completes
    command_request = _op(SET_THERAPY_CONTROL_STATE) + bytes([RUN_THERAPY])
    raw = await channel.request(att.ATT_Write_Request(command.declaration.value_handle, command_request))
    # verdict
    code = _att_error_code(
        raw,
        0x12,
        command.declaration.value_handle,
        "Set Therapy Control State Run during RACP export",
    )
    assert code == 0xFE, (
        f"Set Therapy Control State Run during RACP export returned error code 0x{code:02x}, "
        "expected Procedure Already in Progress 0xfe"
    )


@pytest.mark.tc("IDS/SEN/CBE/BI-04-C")
async def test_IDS_SEN_CBE_BI_04_C(pump, new_phone):
    """IDS.TS.p1 §4.10; IDS 1.0.1 §3.11.2. Incomplete profile write aborted by another command leaves it unconfigured."""
    async def _get_template_flags(channel, command, data, template_number):
        _drain(channel)
        await write_characteristic_value(channel, command.declaration.value_handle, struct.pack("<H", 0x11EE))
        record = None
        while True:
            kind, handle, value = await channel.next_event(timeout=EVENT_TIMEOUT)
            if kind == "notification" and handle == data.declaration.value_handle:
                record = value
            elif kind == "indication" and handle == command.declaration.value_handle:
                assert value == _op(COMMAND_RESPONSE) + struct.pack("<HB", 0x11EE, COMMAND_SUCCESS), (
                    f"Get Template Status response 0x{value.hex()}"
                )
                break
        assert record is not None and record[:2] == struct.pack("<H", 0x1212), (
            f"unexpected Template Status record: {record}"
        )
        flags_byte = record[6]
        return (flags_byte >> (2 * (template_number - 1))) & 0x03

    # setup: template 2 is configurable (bit 0) and unconfigured (bit 1 == 0)
    _, channel, command, data = await _command_preamble(pump, new_phone)
    flags_before = await _get_template_flags(channel, command, data, 2)
    assert flags_before == 0x01, f"template 2 flags 0x{flags_before:02x}, expected 0x01 (configurable, unconfigured)"
    # procedure: write block 1 of template 2 without End flag, then send Get Available Boluses
    partial = struct.pack("<HBBBHH", 0x0FCC, 0x00, 2, 1, 720, 0xF00A)
    await _send_command(
        channel,
        command,
        partial,
        struct.pack("<HBBB", 0x0FF0, 0x00, 2, 1),
        "partial Write Basal Profile block 1",
    )
    await _send_command(
        channel,
        command,
        struct.pack("<H", 0x1188),
        struct.pack("<HB", 0x11B4, 0x00),
        "interrupting Get Available Boluses",
    )
    # finishing block 2 after the interrupting command must fail plausibility check
    finish = struct.pack("<HBBBHH", 0x0FCC, 0x01, 2, 2, 720, 0xF00A)
    await _send_command(
        channel,
        command,
        finish,
        _op(COMMAND_RESPONSE) + struct.pack("<HB", 0x0FCC, 0x75),
        "interrupted Write Basal Profile finish",
    )
    # verdict: template 2 remains unconfigured
    flags_after = await _get_template_flags(channel, command, data, 2)
    assert (flags_after & 0x02) == 0, f"template 2 flags 0x{flags_after:02x}, must remain unconfigured"
