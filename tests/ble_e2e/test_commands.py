"""What a paired phone can tell the pump to do."""

import pytest
from bumble.att import ATT_Error, ErrorCode

from ble_common.phone import IDD_ANNUNCIATION, IDD_COMMAND, IDD_COMMAND_DATA, IDD_STATUS_READER
from ble_common.steps import (
    CANCEL_TBR,
    COMMANDED,
    RUN,
    STOP,
    STOP_THERAPY,
    alarm_id,
    alarm_type,
    ask,
    clear_alarms,
    find_pump,
    get_ready,
    le16,
    next_value,
    pair,
    raise_alarm,
    read_therapy,
    reconnect,
    result,
    set_bolus,
    set_tbr,
    sfloat,
    start_bolus,
    units,
    wait_until,
)

pytestmark = pytest.mark.asyncio

OCCLUSION, TBR_CANCELED = 0x003C, 0x0333
SUCCESS, NOT_SUPPORTED, INVALID, OUT_OF_RANGE = 0x0F, 0x70, 0x71, 0x73
NOT_APPLICABLE, PLAUSIBILITY, MAX_BOLUSES = 0x74, 0x75, 0x76
CCCD_IMPROPERLY_CONFIGURED = 0xFD

RUN_THERAPY = bytes.fromhex("5A0F 55")
AVAILABLE_BOLUSES = bytes.fromhex("8811")
READ_PROFILE = bytes.fromhex("AA0F 01")
TEMPLATE_STATUS = bytes.fromhex("EE11")
ACTIVE_BASAL = bytes.fromhex("6503")
ACTIVE_BOLUS_IDS = bytes.fromhex("3003")
NO_BOLUS = bytes.fromhex("3F03 00")
DELIVERED_INSULIN = bytes.fromhex("C003")
PROGRAMMED, DELIVERED = 0x0F, 0x3C


def cancel_bolus(bolus_id):
    return bytes.fromhex("7811") + le16(bolus_id)


def write_profile(first_block, blocks, last, template=1):
    flags = (1 if last else 0) | (2 if len(blocks) > 1 else 0) | (4 if len(blocks) > 2 else 0)
    data = b"".join(le16(minutes) + units(rate) for minutes, rate in blocks)
    return bytes([0xCC, 0x0F, flags, template, first_block]) + data


async def read_profile(commands, data, template=1):
    """Returns the (minutes, rate) blocks, or the refusal."""
    request = READ_PROFILE[:2] + bytes([template])
    answer = await ask(commands, request)
    blocks = []
    while not data.empty():  # All notifications come before the answer.
        record = data.get_nowait()
        assert record[:2] == bytes.fromhex("C30F") and record[3:5] == bytes([template, len(blocks) + 1])
        for i in range(5, len(record), 4):
            blocks.append((int.from_bytes(record[i : i + 2], "little"), round(sfloat(record[i + 2 : i + 4]), 2)))
    return blocks if answer == result(request, SUCCESS) else answer


async def test_commands_need_a_paired_phone(pump, new_phone):
    phone = await new_phone()
    await pump.open_pairing_window()
    await phone.connect(await find_pump(phone))
    with pytest.raises(ATT_Error) as refused:
        await phone.write(IDD_COMMAND, STOP_THERAPY)
    assert refused.value.error_code == ErrorCode.INSUFFICIENT_AUTHENTICATION


async def test_commands_the_pump_cannot_do(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    with pytest.raises(ATT_Error) as refused:
        await phone.write(IDD_COMMAND, CANCEL_TBR)
    assert refused.value.error_code == CCCD_IMPROPERLY_CONFIGURED

    commands = await phone.subscribe(IDD_COMMAND)
    with pytest.raises(ATT_Error) as refused:
        await commands[0].write_value(READ_PROFILE, with_response=True)  # Its answer uses Command Data.
    assert refused.value.error_code == CCCD_IMPROPERLY_CONFIGURED
    for malformed in (b"", b"\x5a", bytes(18)):
        with pytest.raises(ATT_Error):
            await commands[0].write_value(malformed, with_response=True)

    start_priming, pause = bytes.fromhex("A911"), bytes.fromhex("5A0F 3C")
    assert await ask(commands, start_priming) == result(start_priming, NOT_SUPPORTED)
    assert await ask(commands, pause) == result(pause, INVALID)
    extended = bytes.fromhex("4B11 00 3C") + units(1) + units(1) + le16(30)
    assert await ask(commands, extended) == result(extended, INVALID)


async def test_alarm_is_snoozed_and_confirmed(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    commands = await phone.subscribe(IDD_COMMAND)
    await clear_alarms(pump, OCCLUSION)
    before = await phone.read(IDD_ANNUNCIATION)
    try:
        await raise_alarm(pump, OCCLUSION)
        alarm = await phone.read(IDD_ANNUNCIATION)
        assert alarm_type(alarm) == OCCLUSION
        instance = le16(alarm_id(alarm))
        assert await ask(commands, bytes.fromhex("690F") + instance) == bytes.fromhex("960F") + instance
        after = await phone.read(IDD_ANNUNCIATION)
        # A snoozed alarm lets the next one through.
        assert after == (alarm[:5] + b"\x3c" if len(before) == 1 else before)

        confirm = bytes.fromhex("990F") + instance
        assert await ask(commands, confirm) == bytes.fromhex("A50F") + instance
        assert await phone.read(IDD_ANNUNCIATION) == before
        assert await ask(commands, confirm) == result(confirm, NOT_APPLICABLE)
    finally:
        await clear_alarms(pump, OCCLUSION)


async def test_basal_profile_can_be_read(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    commands = await phone.subscribe(IDD_COMMAND)
    _, data = await phone.subscribe(IDD_COMMAND_DATA)
    blocks = await read_profile(commands, data)
    if blocks != result(READ_PROFILE, NOT_APPLICABLE):
        assert sum(minutes for minutes, _ in blocks) == 1440
    assert await ask(commands, TEMPLATE_STATUS) == result(TEMPLATE_STATUS, SUCCESS)
    assert (await next_value(data))[:6] == bytes([0x12, 0x12, 0x33, 1, 3, 24])


@pytest.mark.virtual_only
async def test_basal_templates_can_be_read_switched_and_reset(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    commands = await phone.subscribe(IDD_COMMAND)
    reader = await phone.subscribe(IDD_STATUS_READER)
    _, data = await phone.subscribe(IDD_COMMAND_DATA)
    original = await read_profile(commands, data)
    assert await ask(commands, write_profile(1, [(720, 0.5), (720, 0.75)], last=True, template=3)) == bytes.fromhex(
        "F00F 01 03 01"
    )
    assert await read_profile(commands, data, template=3) == [(720, 0.5), (720, 0.75)]
    assert await read_profile(commands, data) == original
    await get_ready(pump, phone)
    assert await ask(commands, bytes.fromhex("2E12 01 03")) == bytes.fromhex("4712 01 03")
    assert await ask(commands, bytes.fromhex("4812")) == bytes.fromhex("7412 01 03")
    active = await ask(reader, ACTIVE_BASAL)
    assert active[:4] == bytes.fromhex("6A03 00 03")
    assert sfloat(active[4:6]) in (0.5, 0.75)
    reset = bytes.fromhex("1D12 01 03")
    assert await ask(commands, reset) == result(reset, NOT_APPLICABLE)
    assert await ask(commands, bytes.fromhex("2E12 01 01")) == bytes.fromhex("4712 01 01")
    assert await ask(commands, reset) == bytes.fromhex("2112 01 03")
    assert await read_profile(commands, data, template=3) == result(READ_PROFILE, NOT_APPLICABLE)


@pytest.mark.virtual_only
async def test_bolus_is_delivered(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    commands = await phone.subscribe(IDD_COMMAND)
    reader = await phone.subscribe(IDD_STATUS_READER)
    refused = set_bolus(1)
    assert await ask(commands, refused) == result(refused, NOT_APPLICABLE)  # Not ready yet.
    assert await ask(commands, AVAILABLE_BOLUSES) == bytes.fromhex("B411 00")
    await get_ready(pump, phone)
    assert await ask(commands, AVAILABLE_BOLUSES) == bytes.fromhex("B411 01")

    bolus_id = await start_bolus(commands, 1)
    assert await ask(reader, ACTIVE_BOLUS_IDS) == bytes.fromhex("3F03 01") + le16(bolus_id)
    details = bytes.fromhex("5603") + le16(bolus_id)
    programmed = await ask(reader, details + bytes([PROGRAMMED]))
    assert programmed[:6] == bytes.fromhex("5903 04") + le16(bolus_id) + b"\x33"
    assert sfloat(programmed[6:8]) == pytest.approx(1)
    assert programmed[8:] == bytes(4) + bytes([COMMANDED])
    assert 0 <= sfloat((await ask(reader, details + bytes([DELIVERED])))[6:8]) <= 1

    async def bolus_total():
        return (await ask(reader, DELIVERED_INSULIN))[:6]

    await wait_until(bolus_total, bytes.fromhex("CF03 640000FE"), timeout=30)
    await wait_until(lambda: ask(reader, ACTIVE_BOLUS_IDS), NO_BOLUS)


@pytest.mark.virtual_only
async def test_bolus_is_cancelled(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    commands = await phone.subscribe(IDD_COMMAND)
    reader = await phone.subscribe(IDD_STATUS_READER)
    await get_ready(pump, phone)
    too_much, second = set_bolus(20), set_bolus(1)
    assert await ask(commands, too_much) == result(too_much, OUT_OF_RANGE)

    bolus_id = await start_bolus(commands, 5)
    assert await ask(commands, second) == result(second, MAX_BOLUSES)
    other = cancel_bolus(bolus_id + 1)
    assert await ask(commands, other) == result(other, NOT_APPLICABLE)
    assert await ask(commands, cancel_bolus(bolus_id)) == bytes.fromhex("8711") + le16(bolus_id)
    await wait_until(lambda: ask(reader, ACTIVE_BOLUS_IDS), NO_BOLUS)
    again = cancel_bolus(bolus_id)
    assert await ask(commands, again) == result(again, NOT_APPLICABLE)


@pytest.mark.virtual_only
async def test_temp_basal_is_set_changed_and_cancelled(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    commands = await phone.subscribe(IDD_COMMAND)
    reader = await phone.subscribe(IDD_STATUS_READER)
    await get_ready(pump, phone)

    async def tbr():
        """Rate and set duration of the running temp basal."""
        basal = await ask(reader, ACTIVE_BASAL)
        return (round(sfloat(basal[7:9]), 2), int.from_bytes(basal[9:11], "little")) if basal[2] & 1 else None

    first, change = set_tbr(0.5, 30), set_tbr(0, 60, change=True)
    assert await ask(commands, change) == result(change, NOT_APPLICABLE)
    assert await ask(commands, first) == result(first, SUCCESS)
    await wait_until(tbr, (0.5, 30))
    assert await ask(commands, first) == result(first, NOT_APPLICABLE)
    assert await ask(commands, change) == result(change, SUCCESS)
    await wait_until(tbr, (0, 60))
    assert await ask(commands, CANCEL_TBR) == result(CANCEL_TBR, SUCCESS)
    await wait_until(tbr, None)
    assert await ask(commands, CANCEL_TBR) == result(CANCEL_TBR, NOT_APPLICABLE)
    assert alarm_type(await phone.read(IDD_ANNUNCIATION)) != TBR_CANCELED  # The phone did it itself.


@pytest.mark.virtual_only
async def test_therapy_is_stopped_and_resumed(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    commands = await phone.subscribe(IDD_COMMAND)
    await get_ready(pump, phone)
    bolus = set_bolus(1)
    assert await ask(commands, STOP_THERAPY) == result(STOP_THERAPY, SUCCESS)
    await wait_until(lambda: read_therapy(phone), STOP)
    assert await ask(commands, bolus) == result(bolus, NOT_APPLICABLE)

    # Something else blocks delivery too: the phone cannot start the pump.
    await pump.command("ib dispatch UsbConnectionStateChanged 1", r"[Dd]ispatched")
    assert await ask(commands, RUN_THERAPY) == result(RUN_THERAPY, NOT_APPLICABLE)
    await pump.command("ib dispatch UsbConnectionStateChanged 0", r"[Dd]ispatched")
    assert await ask(commands, RUN_THERAPY) == result(RUN_THERAPY, SUCCESS)
    await wait_until(lambda: read_therapy(phone), RUN)


@pytest.mark.virtual_only
async def test_basal_profile_is_written_and_kept(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    commands = await phone.subscribe(IDD_COMMAND)
    _, data = await phone.subscribe(IDD_COMMAND_DATA)
    profile = [(180, 1.0), (330, 1.5), (345, 2.0), (345, 0.5), (240, 1.0)]
    old = await read_profile(commands, data)

    incomplete = write_profile(1, profile[:3], last=True)
    assert await ask(commands, incomplete) == result(incomplete, PLAUSIBILITY)
    too_fast = write_profile(1, [(1440, 20)], last=True)
    assert await ask(commands, too_fast) == result(too_fast, OUT_OF_RANGE)
    assert await ask(commands, write_profile(1, profile[:3], last=False)) == bytes.fromhex("F00F 00 01 01")
    assert await read_profile(commands, data) == old  # This also ends the unfinished write.

    assert await ask(commands, write_profile(1, profile[:3], last=False)) == bytes.fromhex("F00F 00 01 01")
    assert await ask(commands, write_profile(4, profile[3:], last=True)) == bytes.fromhex("F00F 01 01 04")
    assert await read_profile(commands, data) == profile

    await pump.reboot()
    await reconnect(phone)
    commands = await phone.subscribe(IDD_COMMAND)
    _, data = await phone.subscribe(IDD_COMMAND_DATA)
    assert await read_profile(commands, data) == profile


async def test_basal_profile_transaction_rejects_repeated_blocks(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    commands = await phone.subscribe(IDD_COMMAND)
    await phone.subscribe(IDD_COMMAND_DATA)
    first = write_profile(1, [(180, 1.0), (330, 1.5), (345, 2.0)], last=False)
    assert await ask(commands, first) == bytes.fromhex("F00F 00 01 01")
    repeated_index = write_profile(1, [(45, 1.0)], last=False)
    assert await ask(commands, repeated_index) == result(repeated_index, PLAUSIBILITY)

    assert await ask(commands, first) == bytes.fromhex("F00F 00 01 01")
    overlapping_index = write_profile(2, [(45, 1.0)], last=False)
    assert await ask(commands, overlapping_index) == result(overlapping_index, PLAUSIBILITY)
