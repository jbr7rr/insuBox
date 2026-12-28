"""Steps shared by the tests."""

import asyncio
import re


async def find_pump(phone):
    """Look for the open pairing window or the paired pump. Returns the address it uses right now."""
    seen = await phone.scan(5)
    assert seen, "pump is not advertising"
    return seen[0].address


async def pair(pump, phone):
    """Pair `phone` through the pairing window, accepting on both sides. Returns the pump's address on this link."""
    await pump.open_pairing_window()
    address = await find_pump(phone)
    await phone.connect(address)
    since = pump.mark()
    phone_passkey, pump_passkey = await asyncio.gather(phone.pair(), pump.answer_passkey(True, since))
    assert phone_passkey == pump_passkey
    await pump.wait_log(r"BT pairing succeeded", since)
    return address


async def set_time_zone(pump, zone):
    """Choose a time zone on the pump: an IANA name or minutes from UTC."""
    await save_zone_setting(pump, f"ib dispatch SetTimeZone {zone}")


async def save_zone_setting(pump, command):
    """Run a command that changes the time zone setting and wait until it is in flash."""
    since = pump.mark()
    await pump.command(command, re.escape(command))
    # Zephyr can print a log line twice, so skip what an earlier command left behind.
    echo = next(i for i in range(since, len(pump.log)) if command in pump.log[i])
    await pump.wait_log(r"Time zone saved", echo)


async def reconnect(phone):
    """Find the paired pump behind its changing address, connect and encrypt with the stored key."""
    await phone.connect(await phone.pump_identity())
    await phone.encrypt()
