"""Steps shared by the tests."""

import asyncio


async def find_pump(phone):
    """Open pairing must make the pump visible by name. Returns its address."""
    seen = await phone.scan(5)
    assert seen, "pump is not advertising"
    return seen[0].address


async def pair(pump, phone):
    """Pair `phone` through the pairing window, accepting on both sides. Returns the pump address."""
    await pump.open_pairing_window()
    address = await find_pump(phone)
    await phone.connect(address)
    since = pump.mark()
    phone_passkey, pump_passkey = await asyncio.gather(phone.pair(), pump.answer_passkey(True, since))
    assert phone_passkey == pump_passkey
    await pump.wait_log(r"BT pairing succeeded", since)
    return address


async def reconnect(pump, phone, address):
    """Connect a bonded phone again and encrypt with the stored key."""
    await phone.connect(address)
    await phone.encrypt()
