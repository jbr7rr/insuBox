"""What a paired phone can read from the pump's history."""

import asyncio

import pytest
from bumble.att import ATT_Error, ErrorCode

from ble_common.phone import IDD_COMMAND, IDD_HISTORY_DATA, IDD_RECORD_ACCESS, IDD_STATUS_READER
from ble_common.steps import (
    CANCEL_TBR,
    COMMANDED,
    STOP,
    STOP_THERAPY,
    ask,
    find_pump,
    get_ready,
    le16,
    next_value,
    pair,
    read_therapy,
    reconnect,
    result,
    set_bolus,
    set_tbr,
    sfloat,
    start_bolus,
    wait_until,
)

pytestmark = pytest.mark.asyncio

REPORT, ABORT, COUNT = 0x33, 0x55, 0x5A
SUCCESS, NO_RECORDS, NOT_COMPLETED = 0xF0, 0x06, 0x08
COMMAND_SUCCESS = 0x0F
PROCEDURE_IN_PROGRESS, CCCD_IMPROPERLY_CONFIGURED = 0xFE, 0xFD

REFERENCE_TIME, BASAL_RATE_CHANGED = 0x000F, 0x0099
BOLUS_PROGRAMMED, BOLUS_DELIVERED, BOLUS_DELIVERED_2 = 0x005A, 0x0069, 0x0096
TBR_STARTED, TBR_ENDED = 0x00A5, 0x00AA


def request(op_code, first=None):
    """All records, or those from number `first` on."""
    return bytes([op_code, 0x33, 0x0F] if first is None else [op_code, 0x55, 0x0F]) + (
        b"" if first is None else first.to_bytes(4, "little")
    )


def response(op_code, code):
    return bytes([0x0F, 0x0F, op_code, code])


class History:
    """The two characteristics of the history."""

    @classmethod
    async def open(cls, phone):
        self = cls()
        _, self.data = await phone.subscribe(IDD_HISTORY_DATA)
        self.control = await phone.subscribe(IDD_RECORD_ACCESS)
        return self

    async def start(self, value):
        await self.control[0].write_value(value, with_response=True)

    async def count(self, first=None):
        answer = await ask(self.control, request(COUNT, first))
        assert answer[:2] == bytes([0x66, 0x0F])
        return int.from_bytes(answer[2:], "little")

    def received(self):
        """Records so far as (number, type, data)."""
        records = []
        while not self.data.empty():
            raw = bytes(self.data.get_nowait())
            assert raw[6:8] == bytes(2)  # Every event has its own reference time.
            records.append((int.from_bytes(raw[2:6], "little"), int.from_bytes(raw[:2], "little"), raw[8:]))
        return records

    async def read(self, first=None):
        await self.start(request(REPORT, first))
        answer = await next_value(self.control[1], timeout=60)
        records = self.received()
        assert answer == response(REPORT, SUCCESS if records else NO_RECORDS)
        numbers = [number for number, _, _ in records]
        assert numbers == sorted(set(numbers))
        return records


async def fill_history(commands, changes):
    """Add temp basals, which are 6 records each."""
    for _ in range(changes):
        tbr = set_tbr(0.5, 30)
        assert await ask(commands, tbr) == result(tbr, COMMAND_SUCCESS)
        assert await ask(commands, CANCEL_TBR) == result(CANCEL_TBR, COMMAND_SUCCESS)


async def test_history_needs_a_paired_phone(pump, new_phone):
    phone = await new_phone()
    await pump.open_pairing_window()
    await phone.connect(await find_pump(phone))
    with pytest.raises(ATT_Error) as refused:
        await phone.write(IDD_RECORD_ACCESS, request(REPORT))
    assert refused.value.error_code == ErrorCode.INSUFFICIENT_AUTHENTICATION


async def test_history_is_complete_and_can_be_synced(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    control = await phone.subscribe(IDD_RECORD_ACCESS)
    with pytest.raises(ATT_Error) as refused:
        await control[0].write_value(request(REPORT), with_response=True)  # Its records use History Data.
    assert refused.value.error_code == CCCD_IMPROPERLY_CONFIGURED

    history = await History.open(phone)
    count = await history.count()
    records = await history.read()
    assert len(records) == count
    if records:
        last = records[-1][0]
        assert await history.read(last) == records[-1:]
        assert await history.read(last + 1) == []
        assert await history.count(last + 1) == 0
        half = records[len(records) // 2 :]
        assert await history.read(half[0][0]) == half
    delete = bytes.fromhex("3C 33 0F")
    assert await ask(history.control, delete) == response(0x3C, 0x02)
    assert await history.count() == count
    assert await ask(history.control, bytes([ABORT, 0x0F])) == response(ABORT, SUCCESS)


@pytest.mark.virtual_only
async def test_new_events_follow_after_a_reboot(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    commands = await phone.subscribe(IDD_COMMAND)
    reader = await phone.subscribe(IDD_STATUS_READER)
    history = await History.open(phone)
    await get_ready(pump, phone)
    first = (await history.read())[-1][0] + 1

    bolus_id = await start_bolus(commands, 1)
    await wait_until(lambda: ask(reader, bytes.fromhex("3003")), bytes.fromhex("3F03 00"), timeout=30)
    await fill_history(commands, 1)
    before = await history.read(first)

    await pump.reboot()
    await reconnect(phone)
    history = await History.open(phone)
    after = await history.read(first)
    assert after[: len(before)] == before

    events = {kind: data for _, kind, data in before}
    for kind in (BOLUS_PROGRAMMED, BOLUS_DELIVERED):
        assert events[kind][:3] == le16(bolus_id) + b"\x33"
        assert sfloat(events[kind][3:5]) == pytest.approx(1)
    assert events[BOLUS_DELIVERED_2] == bytes([0x03, 0, 0, 0, 0, COMMANDED, 0x33])
    assert sfloat(events[TBR_STARTED][2:4]) == pytest.approx(0.5)
    assert events[TBR_ENDED] == bytes([0, 0x33, 0, 0, 0x3C])
    assert events[REFERENCE_TIME][-2:] == bytes(2)  # UTC
    kinds = [kind for _, kind, _ in before]
    assert kinds[kinds.index(TBR_STARTED) + 1] == BASAL_RATE_CHANGED


@pytest.mark.virtual_only
async def test_stop_works_during_an_export(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    commands = await phone.subscribe(IDD_COMMAND)
    history = await History.open(phone)
    await get_ready(pump, phone)
    await fill_history(commands, 40)

    await history.start(request(REPORT))
    await next_value(history.data)
    with pytest.raises(ATT_Error) as refused:
        await commands[0].write_value(set_bolus(1), with_response=True)
    assert refused.value.error_code == PROCEDURE_IN_PROGRESS
    assert await ask(commands, STOP_THERAPY) == result(STOP_THERAPY, COMMAND_SUCCESS)
    assert await next_value(history.control[1]) == response(REPORT, NOT_COMPLETED)
    await wait_until(lambda: read_therapy(phone), STOP)
    history.received()
    assert len(await history.read()) > 240


@pytest.mark.virtual_only
async def test_export_can_be_aborted_and_survives_a_lost_link(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    commands = await phone.subscribe(IDD_COMMAND)
    history = await History.open(phone)
    await get_ready(pump, phone)
    await fill_history(commands, 40)

    await history.start(request(REPORT))
    await next_value(history.data)
    assert await ask(history.control, bytes([ABORT, 0x0F])) == response(ABORT, SUCCESS)
    count = len(history.received())
    await asyncio.sleep(0.5)
    assert history.data.empty() and count < 240

    await history.start(request(REPORT))
    await next_value(history.data)
    await phone.disconnect()
    await reconnect(phone)
    history = await History.open(phone)
    assert len(await history.read()) > 240
