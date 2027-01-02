"""What a paired phone can read: status, alarms, basal rate, battery and device information."""

import asyncio
import re
import time

import pytest
from bumble.att import ATT_Error, ATT_Handle_Value_Notification, ErrorCode

from ble_common.phone import (
    BATTERY_LEVEL,
    FIRMWARE_REVISION,
    IDD_ANNUNCIATION,
    IDD_FEATURES,
    IDD_STATUS,
    IDD_STATUS_CHANGED,
    IDD_STATUS_READER,
    MANUFACTURER_NAME,
    MODEL_NUMBER,
    SERIAL_NUMBER,
    SYSTEM_ID,
)
from ble_common.pump import SerialPump
from ble_common.steps import (
    RUN,
    STOP,
    alarm_id,
    alarm_type,
    ask,
    clear_alarms,
    find_pump,
    float32,
    get_ready,
    next_value,
    pair,
    prepare_hardware_pump,
    raise_alarm,
    read_therapy,
    reconnect,
    set_time_zone,
    sfloat,
    wait_until,
)

pytestmark = pytest.mark.asyncio

OCCLUSION, BATTERY_LOW, TBR_OVER = 0x003C, 0x00C3, 0x0330
CCCD_IMPROPERLY_CONFIGURED = 0xFD  # Common Profile and Service Error Codes
RESET_STATUS = bytes.fromhex("0C03 FF00")
RESET_DONE = bytes.fromhex("0303 0C03 0F")
ACTIVE_BASAL = bytes.fromhex("6503")
DAILY_TOTAL = bytes.fromhex("9503")
DELIVERED_INSULIN = bytes.fromhex("C003")
ACTIVE_BOLUS_IDS = bytes.fromhex("3003")
NO_BOLUS = bytes.fromhex("3F03 00")
UNKNOWN_REQUEST = bytes.fromhex("A603")  # Get Counter


async def set_battery(pump, percent):
    await pump.command(f"ib dispatch BatteryStatus {percent} 1", r"Dispatched BatteryStatus")


@pytest.mark.parametrize("uuid", [IDD_ANNUNCIATION, IDD_FEATURES, IDD_STATUS_CHANGED, BATTERY_LEVEL])
async def test_reading_needs_a_paired_phone(pump, new_phone, uuid):
    phone = await new_phone()
    await pump.open_pairing_window()
    await phone.connect(await find_pump(phone))
    with pytest.raises(ATT_Error) as refused:
        await phone.read(uuid)
    assert refused.value.error_code == ErrorCode.INSUFFICIENT_AUTHENTICATION


async def test_device_information(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    assert await phone.read(MANUFACTURER_NAME)
    assert await phone.read(MODEL_NUMBER) == b"InsuBox"
    assert (await phone.read(FIRMWARE_REVISION)).startswith(b"0.")
    assert (await phone.read(SERIAL_NUMBER)).startswith(b"IB-")
    system_id = await phone.read(SYSTEM_ID)
    assert len(system_id) == 8
    assert system_id[5:] == bytes([0, 0, 2])  # Locally administered: no own OUI.
    assert any(system_id[:5])


async def test_features(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    features = await phone.read(IDD_FEATURES)
    assert features[:3] == bytes.fromhex("FFFF00")
    assert features[5:] == bytes([0x26, 0x04, 0])  # Basal rate, absolute TBR, fast bolus, activation type.


async def test_alarms_come_most_serious_first(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    await clear_alarms(pump, OCCLUSION, BATTERY_LOW)
    before = alarm_type(await phone.read(IDD_ANNUNCIATION))
    _, alarms = await phone.subscribe(IDD_ANNUNCIATION)
    try:
        await raise_alarm(pump, OCCLUSION)
        first = await next_value(alarms)
        assert alarm_type(first) == OCCLUSION
        assert first[0] == 0x01 and first[5] == 0x33  # Present and pending.

        await raise_alarm(pump, BATTERY_LOW)
        with pytest.raises(TimeoutError):
            await next_value(alarms, timeout=1)  # Less serious, so the occlusion stays.

        await pump.command(f"ib dispatch AlarmAcknowledge {OCCLUSION}", r"[Dd]ispatched")
        second = await next_value(alarms)
        assert alarm_type(second) in (BATTERY_LOW, before)
        assert alarm_id(second) != alarm_id(first)
    finally:
        await clear_alarms(pump, OCCLUSION, BATTERY_LOW)
    await wait_until(lambda: read_alarm_type(phone), before)


async def read_alarm_type(phone):
    return alarm_type(await phone.read(IDD_ANNUNCIATION))


async def test_alarm_ids_are_not_reused_after_a_restart(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    await raise_alarm(pump, OCCLUSION)
    before = await phone.read(IDD_ANNUNCIATION)
    await phone.turn_off()
    await pump.reboot()
    await phone.turn_on()
    await reconnect(phone)
    await raise_alarm(pump, OCCLUSION)
    after = await phone.read(IDD_ANNUNCIATION)
    await clear_alarms(pump, OCCLUSION)
    assert alarm_type(before) == alarm_type(after) == OCCLUSION
    assert alarm_id(after) != alarm_id(before)


async def test_changes_are_kept_until_the_phone_resets_them(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    reader = await phone.subscribe(IDD_STATUS_READER)
    assert await ask(reader, RESET_STATUS) == RESET_DONE
    await raise_alarm(pump, OCCLUSION)
    assert (await phone.read(IDD_STATUS_CHANGED))[0] & 0x08
    await clear_alarms(pump, OCCLUSION)
    assert (await phone.read(IDD_STATUS_CHANGED))[0] & 0x08
    assert await ask(reader, RESET_STATUS) == RESET_DONE
    assert not (await phone.read(IDD_STATUS_CHANGED))[0] & 0x08


async def test_requests_the_pump_cannot_answer(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    with pytest.raises(ATT_Error) as refused:
        await phone.write(IDD_STATUS_READER, RESET_STATUS)
    assert refused.value.error_code == CCCD_IMPROPERLY_CONFIGURED

    reader = await phone.subscribe(IDD_STATUS_READER)
    for malformed in (b"", b"\x0c", bytes(18)):
        with pytest.raises(ATT_Error):
            await reader[0].write_value(malformed, with_response=True)
    assert await ask(reader, UNKNOWN_REQUEST) == bytes.fromhex("0303 A603 70")
    assert await ask(reader, RESET_STATUS[:3]) == bytes.fromhex("0303 0C03 71")
    assert await ask(reader, RESET_STATUS) == RESET_DONE


@pytest.mark.virtual_only
async def test_pump_only_runs_after_a_time_zone_is_chosen(pump, new_phone, request):
    if isinstance(pump, SerialPump) and not request.config.getoption("--fresh-flash"):
        pytest.skip("requires unset time zone; erase storage and rerun standalone with --fresh-flash")
    phone = await new_phone()
    await pair(pump, phone)
    await prepare_hardware_pump(pump)
    await pump.command("ib dispatch PrimeRequest", r"[Dd]ispatched")

    async def operational():
        return (await phone.read(IDD_STATUS))[1]

    await wait_until(operational, 0x96, timeout=15)
    assert (await phone.read(IDD_STATUS))[0] == STOP

    await set_time_zone(pump, "Europe/Amsterdam")
    await wait_until(lambda: read_therapy(phone), RUN)


@pytest.mark.virtual_only
async def test_delivered_insulin_is_counted(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    reader = await phone.subscribe(IDD_STATUS_READER)
    daily_before = await ask(reader, DAILY_TOTAL)
    delivered_before = await ask(reader, DELIVERED_INSULIN)
    if not isinstance(pump, SerialPump):
        assert daily_before == bytes.fromhex("9A03 0000 0000 0000")
        assert delivered_before == bytes.fromhex("CF03 000000FE 000000FE")
    assert await ask(reader, RESET_STATUS) == RESET_DONE
    bolus_before = float32(delivered_before[2:6])
    daily_bolus_before = sfloat(daily_before[2:4])

    await get_ready(pump, phone)
    await pump.command("ib bolus 1", r"[Dd]ispatched")

    async def bolus_incremented():
        raw = await ask(reader, DELIVERED_INSULIN)
        return raw[:2] == bytes.fromhex("CF03") and abs(float32(raw[2:6]) - (bolus_before + 1.0)) <= 0.01

    await wait_until(bolus_incremented, True, timeout=30)
    daily = await ask(reader, DAILY_TOTAL)
    assert daily[:2] == bytes.fromhex("9A03")
    assert sfloat(daily[2:4]) == pytest.approx(daily_bolus_before + 1.0, abs=0.01)
    assert sfloat(daily[6:8]) == pytest.approx(sfloat(daily[2:4]) + sfloat(daily[4:6]), abs=0.01)
    assert (await phone.read(IDD_STATUS_CHANGED))[0] & 0x10


@pytest.mark.virtual_only
async def test_status_follows_what_blocks_delivery(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    reader = await phone.subscribe(IDD_STATUS_READER)
    await prepare_hardware_pump(pump)
    await set_time_zone(pump, 0)
    await pump.command("ib dispatch PrimeRequest", r"[Dd]ispatched")

    async def therapy():
        return (await phone.read(IDD_STATUS))[0]

    await wait_until(therapy, RUN)
    basal = await ask(reader, ACTIVE_BASAL)
    assert basal[:4] == bytes.fromhex("6A03 00 01")

    await pump.command("ib dispatch UsbConnectionStateChanged 1", r"[Dd]ispatched")
    await wait_until(therapy, STOP)
    assert await ask(reader, ACTIVE_BASAL) == bytes.fromhex("0303 6503 74")
    await pump.command("ib dispatch UsbConnectionStateChanged 0", r"[Dd]ispatched")
    await wait_until(therapy, RUN)

    await pump.command(f"ib dispatch TempBasalRequest 0.5 30 {int(time.time())}", r"[Dd]ispatched")

    async def has_tbr():
        return (await ask(reader, ACTIVE_BASAL))[2] == 0x01

    await wait_until(has_tbr, True)
    tbr = await ask(reader, ACTIVE_BASAL)
    assert len(tbr) == 13
    assert tbr[6] == 0x33  # Absolute
    assert int.from_bytes(tbr[9:11], "little") == 30
    assert 29 <= int.from_bytes(tbr[11:13], "little") <= 30


@pytest.mark.virtual_only
async def test_battery_level(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    await set_battery(pump, 60)
    assert await phone.read(BATTERY_LEVEL) == bytes([60])
    _, levels = await phone.subscribe(BATTERY_LEVEL)
    await set_battery(pump, 59)
    assert await next_value(levels) == bytes([59])
    await set_battery(pump, 59)
    with pytest.raises(TimeoutError):
        await next_value(levels, timeout=1)  # Nothing changed.

    await pump.command("ib dispatch BatteryStatus 0 0", r"Dispatched BatteryStatus")
    with pytest.raises(ATT_Error):
        await phone.read(BATTERY_LEVEL)  # Not measured is not the same as empty.


@pytest.mark.virtual_only
async def test_battery_change_is_sent_after_reconnecting(pump, new_phone):
    """Battery Service 3.1.1: a paired phone must hear about a change it missed."""
    phone = await new_phone()
    await pair(pump, phone)
    await set_battery(pump, 60)
    await phone.subscribe(BATTERY_LEVEL)
    await phone.disconnect()
    await set_battery(pump, 40)
    received = asyncio.Queue()

    def on_connection(connection):
        forward = connection.gatt_client.on_gatt_pdu

        def on_pdu(pdu):
            if isinstance(pdu, ATT_Handle_Value_Notification):
                received.put_nowait(pdu.attribute_value)
            forward(pdu)

        connection.gatt_client.on_gatt_pdu = on_pdu

    phone.device.once("connection", on_connection)
    await reconnect(phone)
    assert await next_value(received) == bytes([40])


@pytest.mark.virtual_only
async def test_phone_sees_the_bolus_until_it_is_cancelled(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    reader = await phone.subscribe(IDD_STATUS_READER)
    await get_ready(pump, phone)
    assert await ask(reader, ACTIVE_BOLUS_IDS) == NO_BOLUS

    since = pump.mark()
    await pump.command("ib bolus 5", r"[Dd]ispatched")
    line = await pump.wait_log(r"answered: accepted \(kind=0 reason=0 bolus=\d+\)", since)
    bolus_id = int(re.search(r"bolus=(\d+)", str(line)).group(1))
    expected = bytes.fromhex("3F03 01") + bolus_id.to_bytes(2, "little")
    await wait_until(lambda: ask(reader, ACTIVE_BOLUS_IDS), expected)
    assert (await phone.read(IDD_STATUS_CHANGED))[0] & 0x40

    since = pump.mark()
    await pump.command(f"ib dispatch CancelBolus {bolus_id + 1}", r"[Dd]ispatched")
    await pump.wait_log(r"answered: refused \(kind=1", since)
    assert await ask(reader, ACTIVE_BOLUS_IDS) == expected
    await pump.command(f"ib dispatch CancelBolus {bolus_id}", r"[Dd]ispatched")
    await wait_until(lambda: ask(reader, ACTIVE_BOLUS_IDS), NO_BOLUS)


@pytest.mark.virtual_only
async def test_stop_is_kept_after_a_restart(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    await get_ready(pump, phone)

    await pump.command("ib dispatch StopTherapy", r"[Dd]ispatched")
    await wait_until(lambda: read_therapy(phone), STOP)
    await pump.reboot()
    await reconnect(phone)
    if isinstance(pump, SerialPump):
        await pump.command(f"ib dispatch SetClock {int(time.time())}", r"Dispatched SetClock")
    await pump.command("ib dispatch PrimeRequest", r"[Dd]ispatched")

    async def operational():
        return (await phone.read(IDD_STATUS))[1]

    await wait_until(operational, 0x96, timeout=15)
    assert await read_therapy(phone) == STOP

    await pump.command("ib dispatch ResumeTherapy", r"[Dd]ispatched")
    await wait_until(lambda: read_therapy(phone), RUN)
