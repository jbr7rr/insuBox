"""Steps shared by the tests."""

import asyncio
import re
import time

from .phone import IDD_STATUS
from .pump import SerialPump

RUN, STOP = 0x55, 0x33
COMMANDED = 0x5A
STOP_THERAPY = bytes.fromhex("5A0F 33")
CANCEL_TBR = bytes.fromhex("1111")
NO_ALARM = b"\x00"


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


async def paired_phone(pump, new_phone):
    """Create a phone with the fixture factory and pair it with the pump."""
    phone = await new_phone()
    await pair(pump, phone)
    return phone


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


async def raise_alarm(pump, alarm):
    await pump.command(f"ib dispatch PumpAnnunciationStatus {alarm} 0", f"Annunciation 0x{alarm:04x} raised")


async def clear_alarms(pump, *alarms):
    for alarm in alarms:
        await pump.command(f"ib dispatch PumpAnnunciationStatus {alarm} 1", f"Annunciation 0x{alarm:04x} cleared")


async def next_value(values, timeout=5):
    return bytes(await asyncio.wait_for(values.get(), timeout))


async def ask(reader, request):
    characteristic, answers = reader
    await characteristic.write_value(request, with_response=True)
    return await next_value(answers)


async def wait_until(read, expected, timeout=5):
    deadline = time.monotonic() + timeout
    while (value := await read()) != expected:
        assert time.monotonic() < deadline, f"still {value!r}, expected {expected!r}"
        await asyncio.sleep(0.1)


async def read_therapy(phone):
    return (await phone.read(IDD_STATUS))[0]


def sfloat(raw):
    value = int.from_bytes(raw, "little")
    assert value not in (0x07FE, 0x07FF, 0x0800, 0x0801, 0x0802), f"SFLOAT 0x{value:04x} is a special value"
    mantissa = value & 0x0FFF
    exponent = value >> 12
    if exponent >= 8:
        exponent -= 16
    if mantissa & 0x0800:
        mantissa -= 0x1000
    return mantissa * 10**exponent


def float32(raw):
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


def alarm_type(value):
    return int.from_bytes(value[3:5], "little") if value != NO_ALARM else None


def alarm_id(value):
    return int.from_bytes(value[1:3], "little")


async def prepare_hardware_pump(pump):
    """Set wall clock and clear latched stop on hardware boards that persist state across tests."""
    if isinstance(pump, SerialPump):
        await pump.command(f"ib dispatch SetClock {int(time.time())}", r"Dispatched SetClock")
        await pump.command("ib dispatch ResumeTherapy", r"Dispatched ResumeTherapy")


async def get_ready(pump, phone):
    """Make the simulated pump ready to deliver insulin."""
    await prepare_hardware_pump(pump)
    await set_time_zone(pump, 0)
    await pump.command("ib dispatch PrimeRequest", r"[Dd]ispatched")
    await wait_until(lambda: read_therapy(phone), RUN)


def le16(value):
    return value.to_bytes(2, "little")


def units(value):
    """SFLOAT in steps of 0.01."""
    return le16(0xE000 | round(value * 100))


def set_bolus(amount, activation_type=COMMANDED):
    return bytes.fromhex("4B11 04 33") + units(amount) + bytes(4) + bytes([activation_type])


def set_tbr(rate, minutes, change=False):
    return bytes([0xFF, 0x0F, 0x04 if change else 0, 0x33]) + units(rate) + le16(minutes)


def result(request, code):
    return bytes.fromhex("550F") + request[:2] + bytes([code])


async def start_bolus(commands, amount):
    answer = await ask(commands, set_bolus(amount))
    assert answer[:2] == bytes.fromhex("7711")
    return int.from_bytes(answer[2:], "little")
