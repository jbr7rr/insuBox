"""Setting and reading the pump clock over the Current Time Service."""

import asyncio
import re
import struct
import time

import pytest
from bumble.att import ATT_Error, ErrorCode

from ble_common.phone import CURRENT_TIME, LOCAL_TIME
from ble_common.pump import uptime_ms
from ble_common.steps import find_pump, pair, reconnect, save_zone_setting, set_time_zone

pytestmark = pytest.mark.asyncio

DATA_FIELD_IGNORED = 0x80  # Common Profile and Service Error Code (CTS 1.1 §1.6)
CLOCK_ALARM_RAISED = r"Annunciation 0x0359 raised"
CLOCK_ALARM_CLEARED = r"Annunciation 0x0359 cleared"


def current_time(year, month, day, hour=12, minute=0, second=0):
    return struct.pack("<HBBBBBBBB", year, month, day, hour, minute, second, 0, 0, 0)


def as_current_time(seconds):
    return current_time(*time.gmtime(seconds)[:6])


async def test_time_is_refused_before_pairing(pump, new_phone):
    phone = await new_phone()
    await pump.open_pairing_window()
    await phone.connect(await find_pump(phone))
    with pytest.raises(ATT_Error):
        await phone.read(CURRENT_TIME)


async def test_invalid_times_are_refused(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    before = await phone.read(CURRENT_TIME)

    wrong_dates = [
        current_time(1970, 1, 1),
        current_time(2027, 13, 1),
        current_time(2027, 2, 29),
        current_time(2027, 1, 4, 24),
        current_time(2027, 1, 4, 12, 60),
    ]
    for value in wrong_dates:
        with pytest.raises(ATT_Error) as refused:
            await phone.write(CURRENT_TIME, value)
        assert refused.value.error_code == DATA_FIELD_IGNORED
    with pytest.raises(ATT_Error) as refused:
        await phone.write(CURRENT_TIME, current_time(2027, 1, 4)[:-1])
    assert refused.value.error_code == ErrorCode.INVALID_ATTRIBUTE_LENGTH
    assert (await phone.read(CURRENT_TIME))[:5] == before[:5]


async def test_time_can_be_set(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)

    # Sunday: CTS counts Monday = 1 to Sunday = 7.
    await phone.write(CURRENT_TIME, current_time(2027, 1, 3, 9, 30, 0))
    value = await phone.read(CURRENT_TIME)
    assert value[:6] == current_time(2027, 1, 3, 9, 30)[:6]
    assert value[7] == 7

    now = time.gmtime()
    await phone.write(CURRENT_TIME, current_time(now.tm_year, now.tm_mon, now.tm_mday, *now[3:6]))


async def test_clock_jump_is_noticed_right_away(pump, new_phone):
    """Without a request from the Current Time Service, the pump only checks its clock every 60 s."""
    phone = await new_phone()
    await pair(pump, phone)
    clock = await phone.characteristic(CURRENT_TIME)
    start = time.time()
    try:
        await clock.write_value(as_current_time(start), with_response=True)
        await pump.command("ib dispatch ClockJumpAcknowledge", CLOCK_ALARM_CLEARED)

        # Small and refused changes are not a jump.
        since = pump.mark()
        await clock.write_value(as_current_time(time.time() + 5), with_response=True)
        with pytest.raises(ATT_Error):
            await clock.write_value(current_time(2027, 13, 1), with_response=True)
        await asyncio.sleep(2)
        assert not [line for line in pump.log[since:] if re.search(CLOCK_ALARM_RAISED, line)]

        # Several jumps in a row, so the 60 s check cannot be what notices them.
        for hours in (2, 0, 3, 1):
            since = pump.mark()
            with pytest.raises(ATT_Error):  # Logged right away: marks the moment of the write.
                await clock.write_value(current_time(2027, 13, 1), with_response=True)
            await clock.write_value(as_current_time(time.time() + hours * 3600), with_response=True)
            written = await pump.wait_log(r"Time value is out of range", since)
            raised = await pump.wait_log(CLOCK_ALARM_RAISED, since)
            assert uptime_ms(raised.string) - uptime_ms(written.string) < 1000
    finally:
        await clock.write_value(as_current_time(time.time()), with_response=True)
        await pump.command("ib dispatch ClockJumpAcknowledge", CLOCK_ALARM_CLEARED)


AMSTERDAM_WINTER, AMSTERDAM_SUMMER, TOKYO = bytes([4, 0]), bytes([4, 4]), bytes([36, 0])
ASKS_USER = r"the user has to confirm it"


def zone_saved(minutes):
    return f"Time zone saved, now {minutes} min from UTC"


async def paired_in_amsterdam(pump, new_phone, now=(2027, 1, 4)):
    phone = await new_phone()
    await pair(pump, phone)
    await phone.write(CURRENT_TIME, current_time(*now))
    await pump.command("ib dispatch ClockJumpAcknowledge", r"[Dd]ispatched")
    await save_zone_setting(pump, "ib dispatch SetConfirmPhoneTimeZone 1")
    await set_time_zone(pump, "Europe/Amsterdam")
    return phone


async def restore_clock(pump, phone):
    del phone
    target = int(time.time())
    await pump.command(f"ib dispatch SetClock {target}", r"Dispatched SetClock")
    match = await pump.command("ib time", r"Time: (\d+)")
    observed = int(match.group(1))
    assert target <= observed <= target + 5, f"Clock {observed} did not restore to UTC {target}"
    await pump.command("ib dispatch ClockJumpAcknowledge", r"[Dd]ispatched")


async def test_new_time_zone_waits_for_the_user(pump, new_phone):
    phone = await paired_in_amsterdam(pump, new_phone)
    try:
        assert await phone.read(LOCAL_TIME) == AMSTERDAM_WINTER

        since = pump.mark()
        await phone.write(LOCAL_TIME, TOKYO)
        await pump.wait_log(ASKS_USER, since)
        assert await phone.read(LOCAL_TIME) == AMSTERDAM_WINTER

        # Refused: the same zone does not ask again.
        await pump.command("ib dispatch RefusePhoneTimeZone", r"[Dd]ispatched")
        since = pump.mark()
        await phone.write(LOCAL_TIME, TOKYO)
        await asyncio.sleep(1)
        assert not [line for line in pump.log[since:] if re.search(ASKS_USER, line)]

        await set_time_zone(pump, "Asia/Tokyo")
        assert await phone.read(LOCAL_TIME) == TOKYO
    finally:
        await restore_clock(pump, phone)


async def test_new_time_zone_is_used_at_once_when_automatic(pump, new_phone):
    phone = await paired_in_amsterdam(pump, new_phone)
    try:
        await save_zone_setting(pump, "ib dispatch SetConfirmPhoneTimeZone 0")
        since = pump.mark()
        await phone.write(LOCAL_TIME, TOKYO)
        await pump.wait_log(zone_saved(540), since)
        assert await phone.read(LOCAL_TIME) == TOKYO
    finally:
        await save_zone_setting(pump, "ib dispatch SetConfirmPhoneTimeZone 1")
        await restore_clock(pump, phone)


async def test_summer_time_is_automatic_and_the_phone_can_correct_it(pump, new_phone):
    phone = await paired_in_amsterdam(pump, new_phone, now=(2027, 7, 1))
    try:
        assert await phone.read(LOCAL_TIME) == AMSTERDAM_SUMMER
        since = pump.mark()
        await phone.write(LOCAL_TIME, AMSTERDAM_WINTER)
        await pump.wait_log(zone_saved(60), since)
        assert await phone.read(LOCAL_TIME) == AMSTERDAM_WINTER
    finally:
        await restore_clock(pump, phone)


async def test_time_zone_survives_a_restart(pump, new_phone):
    phone = await paired_in_amsterdam(pump, new_phone)
    try:
        await phone.turn_off()
        await pump.reboot()
        await phone.turn_on()
        await reconnect(phone)
        assert (await phone.read(LOCAL_TIME))[0] == AMSTERDAM_WINTER[0]
    finally:
        await restore_clock(pump, phone)


async def test_invalid_time_zones_are_refused(pump, new_phone):
    phone = await paired_in_amsterdam(pump, new_phone)
    try:
        for value in (b"\x80\x00", b"\x04\xff", b"\x04\x01", b"\x39\x00"):
            with pytest.raises(ATT_Error) as refused:
                await phone.write(LOCAL_TIME, value)
            assert refused.value.error_code == DATA_FIELD_IGNORED
        with pytest.raises(ATT_Error) as refused:
            await phone.write(LOCAL_TIME, b"\x04")
        assert refused.value.error_code == ErrorCode.INVALID_ATTRIBUTE_LENGTH
        assert await phone.read(LOCAL_TIME) == AMSTERDAM_WINTER
    finally:
        await restore_clock(pump, phone)
