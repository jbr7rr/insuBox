"""Setting and reading the pump clock over the Current Time Service."""

import struct
import time

import pytest
from bumble.att import ATT_Error, ErrorCode

from phone import CURRENT_TIME
from steps import find_pump, pair

pytestmark = pytest.mark.asyncio

OUT_OF_RANGE = 0xFF  # Common Profile and Service Error Code


def current_time(year, month, day, hour=12, minute=0, second=0):
    return struct.pack("<HBBBBBBBB", year, month, day, hour, minute, second, 0, 0, 0)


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
        assert refused.value.error_code == OUT_OF_RANGE
    with pytest.raises(ATT_Error) as refused:
        await phone.write(CURRENT_TIME, current_time(2027, 1, 4)[:-1])
    assert refused.value.error_code == ErrorCode.INVALID_ATTRIBUTE_LENGTH
    assert (await phone.read(CURRENT_TIME))[:5] == before[:5]


# On native_sim the firmware reads the host clock, which it may not change.
@pytest.mark.hardware_only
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
