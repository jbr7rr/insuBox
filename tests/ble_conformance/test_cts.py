"""Current Time Service conformance tests from CTS.TS.p4."""

import asyncio
import calendar
import struct
from datetime import date

import pytest
from bumble import att

from ble_common.ggit import (
    CCCD,
    PROP_NOTIFY,
    PROP_READ,
    PROP_WRITE,
    AttChannel,
    CharacteristicSpec,
    find_characteristic,
    read_attribute,
    run_characteristic_ggit,
    run_service_ggit,
    write_characteristic_value,
)
from ble_common.phone import CURRENT_TIME, CURRENT_TIME_SERVICE, LOCAL_TIME
from ble_common.steps import pair, save_zone_setting, set_time_zone

pytestmark = pytest.mark.asyncio

MANUAL_TIME_UPDATE = 0x01
CHANGE_OF_TIME_ZONE = 0x04
CHANGE_OF_DST_OFFSET = 0x08
NONZERO_OFFSET_MINUTES = 60
NONZERO_OFFSET_STEPS = NONZERO_OFFSET_MINUTES // 15
KNOWN_TIME = (2027, 1, 3, 9, 30, 0)  # Sunday
KNOWN_EPOCH = calendar.timegm((*KNOWN_TIME, 0, 0, 0))
SUMMER_TIME = (2027, 7, 1, 12, 0, 0)
SUMMER_EPOCH = calendar.timegm((*SUMMER_TIME, 0, 0, 0))


def _current_time(
    year,
    month,
    day,
    hour=0,
    minute=0,
    second=0,
    day_of_week=None,
    fractions=0,
    adjust_reason=0,
):
    if day_of_week is None:
        day_of_week = date(year, month, day).isoweekday()
    return struct.pack(
        "<HBBBBBBBB",
        year,
        month,
        day,
        hour,
        minute,
        second,
        day_of_week,
        fractions,
        adjust_reason,
    )


def _parse_current_time(value):
    assert len(value) == 10, f"Current Time is {len(value)} octets, expected 10"
    year, month, day, hour, minute, second, day_of_week, fractions, adjust_reason = struct.unpack(
        "<HBBBBBBBB", value
    )
    try:
        local_date = date(year, month, day)
    except ValueError as error:
        raise AssertionError(f"Current Time has an invalid date: {value.hex()}") from error
    assert hour <= 23 and minute <= 59 and second <= 59, (
        f"Current Time has an invalid time of day: {value.hex()}"
    )
    return {
        "year": year,
        "month": month,
        "day": day,
        "hour": hour,
        "minute": minute,
        "second": second,
        "day_of_week": day_of_week,
        "expected_day_of_week": local_date.isoweekday(),
        "fractions": fractions,
        "adjust_reason": adjust_reason,
    }


def _epoch_of(info):
    return calendar.timegm(
        (info["year"], info["month"], info["day"], info["hour"], info["minute"], info["second"], 0, 0, 0)
    )


def _check_notification(notification, value_handle, required_adjust_reason):
    handle, value = notification
    assert handle == value_handle, f"notification handle 0x{handle:04x}, expected 0x{value_handle:04x}"
    info = _valid_current_time(value)
    assert info["adjust_reason"] & required_adjust_reason == required_adjust_reason, (
        f"Current Time adjust reason 0x{info['adjust_reason']:02x} is missing "
        f"0x{required_adjust_reason:02x}"
    )
    assert info["adjust_reason"] & ~0x0F == 0, (
        f"Current Time adjust reason 0x{info['adjust_reason']:02x} has reserved bits set"
    )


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


def _check_write_result(raw, handle, message):
    # CTS allows a Write Response or ATT 0x80 for ignored fields; the caller verifies
    # Upper Tester receipt in both cases.
    if raw == b"\x13":
        return
    code = _att_error_code(raw, 0x12, handle, message)
    assert code == 0x80, f"{message}: returned error code 0x{code:02x}, expected 0x80"


async def _write_raw(channel, handle, value):
    return await channel.request(att.ATT_Write_Request(handle, value))


async def _cts_phone(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    return phone


async def _locate(channel, characteristic_uuid):
    located = await find_characteristic(channel, CURRENT_TIME_SERVICE, characteristic_uuid)
    assert len(located) == 1, f"expected one {characteristic_uuid.to_hex_str()} characteristic, found {len(located)}"
    return located[0]


def _cccd_handle(located):
    matches = [descriptor.handle for descriptor in located.descriptors if descriptor.uuid == CCCD]
    assert len(matches) == 1, f"expected one CCCD descriptor, found {len(matches)}"
    return matches[0]


async def _configure_notifications(channel, cccd, enabled):
    await write_characteristic_value(channel, cccd, b"\x00\x00")
    if enabled:
        await write_characteristic_value(channel, cccd, b"\x01\x00")
    expected = b"\x01\x00" if enabled else b"\x00\x00"
    value = await read_attribute(channel, cccd)
    assert value == expected, f"CCCD read 0x{value.hex()}, expected 0x{expected.hex()}"


async def _upper_tester_time(pump):
    match = await pump.command("ib time", r"Time: (\d+)")
    return int(match.group(1))


async def _upper_tester_set_time(pump, timestamp):
    await pump.command(f"ib dispatch SetClock {timestamp}", r"Dispatched SetClock")
    await pump.command("ib dispatch ClockJumpAcknowledge", r"Dispatched ClockJumpAcknowledge")
    observed = await _upper_tester_time(pump)
    assert timestamp <= observed <= timestamp + 3, (
        f"Upper Tester clock {observed} did not take requested time {timestamp}"
    )


async def _manual_time_target(pump):
    current = await _upper_tester_time(pump)
    return max(current + 300, KNOWN_EPOCH)


async def _wait_local_time(channel, handle, expected, timeout=5):
    deadline = asyncio.get_running_loop().time() + timeout
    while True:
        value = await read_attribute(channel, handle)
        if value == expected:
            return value
        assert asyncio.get_running_loop().time() < deadline, (
            f"Local Time Information is 0x{value.hex()}, expected 0x{expected.hex()}"
        )
        await asyncio.sleep(0.1)


async def _notification_or_none(channel, phone, handle, timeout=2):
    try:
        return await channel.next_notification(timeout)
    except TimeoutError:
        assert phone.connected, "connection was lost before the Current Time check"
        await read_attribute(channel, handle)
        assert phone.connected, "connection was lost during the Current Time check"
        return None


def _valid_current_time(value):
    info = _parse_current_time(value)
    assert info["day_of_week"] == info["expected_day_of_week"], (
        f"Current Time day of week {info['day_of_week']}, expected {info['expected_day_of_week']}"
    )
    assert info["fractions"] == 0, f"Fraction 256 is {info['fractions']}, expected 0"
    return info


def _valid_local_time(value):
    assert len(value) == 2, f"Local Time Information is {len(value)} octets, expected 2"
    steps, dst = struct.unpack("<bB", value)
    assert -48 <= steps <= 56, f"Local Time Information time zone {steps} steps is out of range"
    assert dst in (0, 2, 4, 8), f"Local Time Information DST offset {dst} steps is invalid"


@pytest.mark.tc("CTS/SR/SGGIT/SER/BV-01-C")
async def test_CTS_SR_SGGIT_SER_BV_01_C(pump, new_phone):
    """CTS.TS.p4 §4.3 Table 4.2; CTS 1.1 §2. Current Time Service is one primary service with Current Time."""
    # setup
    phone = await _cts_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    # procedure: GATT.TS.p26 §6.3.1 SGGIT/SER
    result = await run_service_ggit(
        channel,
        CURRENT_TIME_SERVICE,
        unique=True,
        mandatory_characteristics=(CURRENT_TIME,),
    )
    # verdict
    assert result.instances
    assert result.discovered_ranges == [
        (instance.start_handle, instance.end_handle) for instance in result.instances
    ]


@pytest.mark.tc("CTS/SR/SGGIT/CHA/BV-02-C")
async def test_CTS_SR_SGGIT_CHA_BV_02_C(pump, new_phone):
    """CTS.TS.p4 §4.3 Table 4.2; CTS 1.1 §3.1. Current Time is readable, writable and notifiable."""
    # setup
    phone = await _cts_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    spec = CharacteristicSpec(
        uuid=CURRENT_TIME,
        properties=PROP_READ | PROP_WRITE | PROP_NOTIFY,
        value_length=10,
        volatile=True,
        validate_value=_valid_current_time,
    )
    # procedure: GATT.TS.p26 §6.3.2 SGGIT/CHA, value length 10, Skip-Write
    results = await run_characteristic_ggit(channel, CURRENT_TIME_SERVICE, spec)
    # verdict
    assert len(results) == 1
    assert results[0].value is not None
    _valid_current_time(results[0].value)
    cccd = [descriptor for descriptor in results[0].descriptors if descriptor.uuid == CCCD]
    assert len(cccd) == 1
    assert cccd[0].value is not None and len(cccd[0].value) == 2


@pytest.mark.tc("CTS/SR/SGGIT/CHA/BV-04-C")
async def test_CTS_SR_SGGIT_CHA_BV_04_C(pump, new_phone):
    """CTS.TS.p4 §4.3 Table 4.2; CTS 1.1 §3.2. Local Time Information is readable, writable and two octets."""
    # setup
    phone = await _cts_phone(pump, new_phone)
    await set_time_zone(pump, NONZERO_OFFSET_MINUTES)
    channel = AttChannel(phone.connection)
    spec = CharacteristicSpec(
        uuid=LOCAL_TIME,
        properties=PROP_READ | PROP_WRITE,
        value_length=2,
        validate_value=_valid_local_time,
    )
    # procedure: GATT.TS.p26 §6.3.2 SGGIT/CHA, value length 2, Skip-Write
    results = await run_characteristic_ggit(channel, CURRENT_TIME_SERVICE, spec)
    # verdict
    assert len(results) == 1
    assert results[0].value is not None
    _valid_local_time(results[0].value)


@pytest.mark.tc("CTS/SR/CCR/BV-01-C")
async def test_CTS_SR_CCR_BV_01_C(pump, new_phone):
    """CTS.TS.p4 §4.4; CTS 1.1 §3.1.1. Current Time matches the local device time read by the Upper Tester."""
    # setup
    phone = await _cts_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    located = await _locate(channel, CURRENT_TIME)
    await _upper_tester_set_time(pump, KNOWN_EPOCH)
    await set_time_zone(pump, NONZERO_OFFSET_MINUTES)
    # procedure: Lower Tester reads, Upper Tester reads its clock around the ATT exchange
    upper_before = await _upper_tester_time(pump)
    value = await read_attribute(channel, located.declaration.value_handle)
    upper_after = await _upper_tester_time(pump)
    # verdict
    info = _valid_current_time(value)
    read_epoch = _epoch_of(info)
    offset_seconds = NONZERO_OFFSET_MINUTES * 60
    utc_before = upper_before - 1
    utc_after = upper_after + 1
    local_before = utc_before + offset_seconds
    local_after = utc_after + offset_seconds
    if local_before <= read_epoch <= local_after:
        return
    assert utc_before <= read_epoch <= utc_after, (
        f"Current Time read {read_epoch} is outside the UTC window {utc_before}..{utc_after} "
        f"and the local device time window {local_before}..{local_after} "
        f"at UTC offset +{NONZERO_OFFSET_MINUTES} minutes"
    )
    raise AssertionError(
        f"Current Time read {read_epoch} does not match local device time "
        f"{local_before}..{local_after} at UTC offset +{NONZERO_OFFSET_MINUTES} minutes"
    )


@pytest.mark.tc("CTS/SR/CCR/BV-02-C")
async def test_CTS_SR_CCR_BV_02_C(pump, new_phone):
    """CTS.TS.p4 §4.4; CTS 1.1 §3.2.1. Local Time Information reports the configured nonzero offset."""
    # setup
    phone = await _cts_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    located = await _locate(channel, LOCAL_TIME)
    await set_time_zone(pump, NONZERO_OFFSET_MINUTES)
    expected = bytes([NONZERO_OFFSET_STEPS, 0])
    # procedure: Upper Tester state is the configured offset; Lower Tester reads the characteristic
    value = await _wait_local_time(channel, located.declaration.value_handle, expected)
    # verdict
    _valid_local_time(value)
    assert value == expected, f"Local Time Information is 0x{value.hex()}, expected 0x{expected.hex()}"


@pytest.mark.tc("CTS/SR/CCC/BV-01-C")
async def test_CTS_SR_CCC_BV_01_C(pump, new_phone):
    """CTS.TS.p4 §4.5; CTS 1.1 §3.1.2. Current Time notifications can be disabled, enabled and read back."""
    # setup
    phone = await _cts_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    located = await _locate(channel, CURRENT_TIME)
    cccd = _cccd_handle(located)
    # procedure
    await write_characteristic_value(channel, cccd, b"\x00\x00")
    await write_characteristic_value(channel, cccd, b"\x01\x00")
    value = await read_attribute(channel, cccd)
    # verdict
    assert value == b"\x01\x00", f"CCCD read 0x{value.hex()}, expected 0x0100"


@pytest.mark.tc("CTS/SR/CSP/BV-01-C")
async def test_CTS_SR_CSP_BV_01_C(pump, new_phone):
    """CTS.TS.p4 §4.7; CTS 1.1 §3.1.2. Time updates send no notification while notifications are disabled."""
    # setup
    phone = await _cts_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    located = await _locate(channel, CURRENT_TIME)
    await _configure_notifications(channel, _cccd_handle(located), enabled=False)
    # procedure: Upper Tester drives a manual time update to a distinct time
    target = await _manual_time_target(pump)
    await _upper_tester_set_time(pump, target)
    notification = await _notification_or_none(
        channel, phone, located.declaration.value_handle, timeout=1
    )
    # verdict
    assert notification is None, "unexpected Current Time notification while notifications are disabled"


@pytest.mark.tc("CTS/SR/CSP/BV-02-C")
async def test_CTS_SR_CSP_BV_02_C(pump, new_phone):
    """CTS.TS.p4 §4.7; CTS 1.1 §3.1.2.1. A manual time update sends a correctly formatted notification."""
    # setup
    phone = await _cts_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    located = await _locate(channel, CURRENT_TIME)
    await _configure_notifications(channel, _cccd_handle(located), enabled=True)
    # procedure: Upper Tester drives a manual time update to a distinct time
    target = await _manual_time_target(pump)
    await _upper_tester_set_time(pump, target)
    notification = await _notification_or_none(
        channel, phone, located.declaration.value_handle
    )
    # verdict
    assert notification is not None, "no Current Time notification after manual time update"
    _check_notification(notification, located.declaration.value_handle, MANUAL_TIME_UPDATE)


@pytest.mark.tc("CTS/SR/CSP/BV-03-C")
async def test_CTS_SR_CSP_BV_03_C(pump, new_phone):
    """CTS.TS.p4 §4.7.1 Table 4.3; CTS 1.1 §3.1.2.3. A manual time zone change notifies with its adjust reason."""
    # setup
    phone = await _cts_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    located = await _locate(channel, CURRENT_TIME)
    await _upper_tester_set_time(pump, KNOWN_EPOCH)
    await save_zone_setting(pump, "ib dispatch SetTimeZone 0")
    await _configure_notifications(channel, _cccd_handle(located), enabled=True)
    # procedure: Upper Tester changes the time zone by +60 minutes
    await save_zone_setting(pump, f"ib dispatch SetTimeZone {NONZERO_OFFSET_MINUTES}")
    notification = await _notification_or_none(
        channel, phone, located.declaration.value_handle
    )
    # verdict
    assert notification is not None, "no Current Time notification after time zone change"
    _check_notification(
        notification,
        located.declaration.value_handle,
        CHANGE_OF_TIME_ZONE | MANUAL_TIME_UPDATE,
    )


@pytest.mark.tc("CTS/SR/CSP/BV-04-C")
async def test_CTS_SR_CSP_BV_04_C(pump, new_phone):
    """CTS.TS.p4 §4.7.1 Table 4.3; CTS 1.1 §3.1.2.4. A DST offset change notifies with its adjust reason."""
    # setup: summer time in Amsterdam has a nonzero DST offset with a +60 minute standard offset
    phone = await _cts_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    located = await _locate(channel, CURRENT_TIME)
    local_time = await _locate(channel, LOCAL_TIME)
    await _upper_tester_set_time(pump, SUMMER_EPOCH)
    await set_time_zone(pump, "Europe/Amsterdam")
    await _wait_local_time(channel, local_time.declaration.value_handle, b"\x04\x04")
    await _configure_notifications(channel, _cccd_handle(located), enabled=True)
    # procedure: Upper Tester keeps the +60 minute standard offset and removes the DST offset
    await save_zone_setting(pump, f"ib dispatch SetTimeZone {NONZERO_OFFSET_MINUTES}")
    notification = await _notification_or_none(
        channel, phone, located.declaration.value_handle
    )
    # verdict
    assert notification is not None, "no Current Time notification after DST offset change"
    _check_notification(
        notification,
        located.declaration.value_handle,
        CHANGE_OF_DST_OFFSET | MANUAL_TIME_UPDATE,
    )


@pytest.mark.tc("CTS/SR/CCW/BV-01-C")
async def test_CTS_SR_CCW_BV_01_C(pump, new_phone):
    """CTS.TS.p4 §4.6; CTS 1.1 §3.1.3. A valid Current Time write is received and applied."""
    # setup
    phone = await _cts_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    located = await _locate(channel, CURRENT_TIME)
    await save_zone_setting(pump, "ib dispatch SetTimeZone 0")
    value = _current_time(*KNOWN_TIME)
    # procedure
    raw = await _write_raw(channel, located.declaration.value_handle, value)
    # verdict
    _check_write_result(raw, located.declaration.value_handle, "Current Time write")
    observed = await _upper_tester_time(pump)
    assert abs(observed - KNOWN_EPOCH) <= 2, (
        f"Upper Tester time {observed} does not match written Current Time {KNOWN_EPOCH} within 2 s"
    )


@pytest.mark.tc("CTS/SR/CCW/BI-01-C")
async def test_CTS_SR_CCW_BI_01_C(pump, new_phone):
    """CTS.TS.p4 §4.6; CTS 1.1 §1.6/§3.1.3. An illegal Current Time write returns ATT 0x80 for this handle."""
    # setup
    phone = await _cts_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    located = await _locate(channel, CURRENT_TIME)
    illegal = _current_time(2027, 13, 1, day_of_week=0)
    # procedure
    raw = await _write_raw(channel, located.declaration.value_handle, illegal)
    # verdict
    code = _att_error_code(raw, 0x12, located.declaration.value_handle, "illegal Current Time write")
    assert code == 0x80, f"illegal Current Time write: returned error code 0x{code:02x}, expected 0x80"


@pytest.mark.tc("CTS/SR/CCW/BV-02-C")
async def test_CTS_SR_CCW_BV_02_C(pump, new_phone):
    """CTS.TS.p4 §4.6; CTS 1.1 §3.2.2. A valid Local Time Information write is received and applied."""
    # setup
    phone = await _cts_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    located = await _locate(channel, LOCAL_TIME)
    await _upper_tester_set_time(pump, KNOWN_EPOCH)
    await save_zone_setting(pump, "ib dispatch SetConfirmPhoneTimeZone 0")
    await save_zone_setting(pump, "ib dispatch SetTimeZone 0")
    value = bytes([4, 4])
    since = pump.mark()
    # procedure
    raw = await _write_raw(channel, located.declaration.value_handle, value)
    # verdict
    _check_write_result(raw, located.declaration.value_handle, "Local Time Information write")
    await pump.wait_log(r"Time zone saved, now 120 min from UTC", since)
    readback = await _wait_local_time(channel, located.declaration.value_handle, value)
    assert readback == value, f"Local Time Information read back 0x{readback.hex()}, expected 0x{value.hex()}"


@pytest.mark.tc("CTS/SR/CCW/BI-02-C")
async def test_CTS_SR_CCW_BI_02_C(pump, new_phone):
    """CTS.TS.p4 §4.6; CTS 1.1 §1.6/§3.2.2. Illegal Local Time Information writes return ATT 0x80."""
    # setup
    phone = await _cts_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    located = await _locate(channel, LOCAL_TIME)
    # procedure: illegal Time Zone and illegal DST Offset values
    responses = []
    for value in (bytes([57, 0]), bytes([4, 1])):
        responses.append((value, await _write_raw(channel, located.declaration.value_handle, value)))
    # verdict
    codes = [
        _att_error_code(
            raw,
            0x12,
            located.declaration.value_handle,
            f"illegal Local Time Information write {value.hex()}",
        )
        for value, raw in responses
    ]
    assert codes == [0x80, 0x80], (
        f"illegal Local Time Information writes returned error codes "
        f"0x{codes[0]:02x}, 0x{codes[1]:02x}, expected 0x80, 0x80"
    )


async def test_current_time_validation_helpers():
    value = _current_time(2027, 1, 3, 9, 30, 0)
    info = _parse_current_time(value)
    assert info["expected_day_of_week"] == 7
    _valid_current_time(value)
    with pytest.raises(AssertionError, match="invalid date"):
        _parse_current_time(_current_time(2027, 13, 1, day_of_week=0))


async def test_notification_check_requires_adjust_reason():
    value = _current_time(2027, 1, 3, 9, 30, 0, adjust_reason=MANUAL_TIME_UPDATE)
    _check_notification((0x0012, value), 0x0012, MANUAL_TIME_UPDATE)
    with pytest.raises(AssertionError, match="adjust reason"):
        _check_notification((0x0012, value), 0x0012, CHANGE_OF_TIME_ZONE)


async def test_local_time_validation_helpers():
    _valid_local_time(bytes([4, 0]))
    with pytest.raises(AssertionError, match="time zone"):
        _valid_local_time(bytes([57, 0]))
    with pytest.raises(AssertionError, match="DST offset"):
        _valid_local_time(bytes([4, 1]))
