"""Focused tests for shared GGIT procedures not exercised by DIS reads."""

import struct

import pytest
from bumble import att
from bumble.core import UUID

from ble_common.ggit import (
    PROP_READ,
    CharacteristicSpec,
    find_primary_service_instances,
    run_characteristic_ggit,
    run_service_ggit,
    uuid_forms,
)

SERVICE_UUID = UUID.from_16_bits(0x1805)
CHAR_UUID = UUID.from_16_bits(0x2A2B)
SERVICE_START, SERVICE_END = 0x0010, 0x0018
DECL_HANDLE, VALUE_HANDLE = 0x0011, 0x0012


class FakeChannel:
    mtu = 23

    def __init__(self, handler):
        self.handler = handler
        self.requests: list[bytes] = []

    async def request(self, request):
        raw = bytes(request)
        self.requests.append(raw)
        return self.handler(raw)


def _error(request_opcode: int, handle: int) -> bytes:
    return bytes([0x01, request_opcode]) + struct.pack("<H", handle) + bytes([0x0A])


def _characteristic_handler(
    *,
    initial_value=b"0123456789",
    properties=PROP_READ,
    extra_uuid_entry=False,
    short_value=None,
    uuid_value=None,
):
    state = {"value": initial_value}

    def handler(raw: bytes) -> bytes:
        opcode = raw[0]
        if opcode == 0x06:
            start = struct.unpack_from("<H", raw, 1)[0]
            if start == 1:
                return bytes([0x07]) + struct.pack("<HH", SERVICE_START, SERVICE_END)
            return _error(0x06, start)
        if opcode == 0x08:
            start = struct.unpack_from("<H", raw, 1)[0]
            uuid_bytes = raw[5:]
            if uuid_bytes == b"\x03\x28":
                if start == SERVICE_START:
                    entry = struct.pack("<HBH", DECL_HANDLE, properties, VALUE_HANDLE)
                    return bytes([0x09, 7]) + entry + CHAR_UUID.to_pdu_bytes()
                return _error(0x08, start)
            returned_value = state["value"] if uuid_value is None else uuid_value
            if extra_uuid_entry:
                entry = struct.pack("<H", DECL_HANDLE) + returned_value
                correct = struct.pack("<H", VALUE_HANDLE) + returned_value
                return bytes([0x09, 2 + len(returned_value)]) + entry + correct
            return bytes([0x09, 2 + len(returned_value)]) + struct.pack("<H", VALUE_HANDLE) + returned_value
        if opcode == 0x04:
            return _error(0x04, struct.unpack_from("<H", raw, 1)[0])
        if opcode == 0x0A:
            handle = struct.unpack_from("<H", raw, 1)[0]
            if handle == VALUE_HANDLE:
                returned_value = state["value"] if short_value is None else short_value
                return bytes([0x0B]) + returned_value
            return _error(0x0A, handle)
        if opcode == 0x0C:
            handle, offset = struct.unpack_from("<HH", raw, 1)
            if handle != VALUE_HANDLE:
                return _error(0x0C, handle)
            return bytes([0x0D]) + state["value"][offset : offset + 22]
        raise AssertionError(f"unexpected request {raw.hex()}")

    return handler


def test_uuid_forms_preserve_16_and_128_bit_widths():
    uuid = UUID.from_16_bits(0x180A)
    forms = uuid_forms(uuid)
    assert [len(form.uuid_bytes) for form in forms] == [2, 16]
    assert forms[0].to_pdu_bytes() == bytes.fromhex("0a18")
    assert len(forms[1].to_pdu_bytes()) == 16
    request = bytes(att.ATT_Read_By_Type_Request(1, 0xFFFF, forms[1]))
    assert request[-16:] == forms[1].to_pdu_bytes()
    assert len(request) == 21


@pytest.mark.asyncio
async def test_service_discovery_sends_both_uuid_widths():
    def handler(raw: bytes) -> bytes:
        start = struct.unpack_from("<H", raw, 1)[0]
        if start == 1:
            return bytes([0x07]) + struct.pack("<HH", SERVICE_START, SERVICE_END)
        return _error(0x06, start)

    channel = FakeChannel(handler)
    assert await find_primary_service_instances(channel, SERVICE_UUID) == [
        (SERVICE_START, SERVICE_END)
    ]
    assert [len(raw) for raw in channel.requests] == [9, 9, 23, 23]


@pytest.mark.asyncio
async def test_skip_read_skips_all_value_reads():
    channel = FakeChannel(_characteristic_handler())
    spec = CharacteristicSpec(uuid=CHAR_UUID, properties=PROP_READ, skip_read=True)
    results = await run_characteristic_ggit(channel, SERVICE_UUID, spec)
    assert results[0].value is None
    value_reads = [
        raw for raw in channel.requests if raw[0] in (0x0A, 0x0C) or (raw[0] == 0x08 and raw[5:] != b"\x03\x28")
    ]
    assert value_reads == []


@pytest.mark.asyncio
async def test_inconsistent_uuid_read_is_rejected():
    channel = FakeChannel(
        _characteristic_handler(
            initial_value=b"12345678",
            short_value=b"12345678",
            uuid_value=b"abcdefgh",
        )
    )
    spec = CharacteristicSpec(uuid=CHAR_UUID, properties=PROP_READ, value_length=8)
    with pytest.raises(AssertionError, match="Read using .* returned 6162636465666768, expected 3132333435363738"):
        await run_characteristic_ggit(channel, SERVICE_UUID, spec)


@pytest.mark.asyncio
async def test_inconsistent_short_read_is_rejected():
    channel = FakeChannel(
        _characteristic_handler(
            initial_value=b"0123456789",
            short_value=b"abcdefghij",
        )
    )
    spec = CharacteristicSpec(uuid=CHAR_UUID, properties=PROP_READ)
    with pytest.raises(AssertionError, match="Read Response value .* does not match expected"):
        await run_characteristic_ggit(channel, SERVICE_UUID, spec)


@pytest.mark.asyncio
async def test_volatile_allows_changing_reads():
    channel = FakeChannel(
        _characteristic_handler(
            initial_value=b"0123456789",
            short_value=b"0123456789",
            uuid_value=b"1234567890",
        )
    )
    spec = CharacteristicSpec(uuid=CHAR_UUID, properties=PROP_READ, value_length=10, volatile=True)
    results = await run_characteristic_ggit(channel, SERVICE_UUID, spec)
    assert results[0].value == b"0123456789"


@pytest.mark.asyncio
async def test_extra_read_by_type_entry_is_rejected():
    channel = FakeChannel(_characteristic_handler(extra_uuid_entry=True, initial_value=b"12345678"))
    spec = CharacteristicSpec(uuid=CHAR_UUID, properties=PROP_READ, value_length=8)
    with pytest.raises(AssertionError, match="expected one value at handle"):
        await run_characteristic_ggit(channel, SERVICE_UUID, spec)


@pytest.mark.asyncio
async def test_service_ggit_rejects_missing_mandatory_characteristic():
    def handler(raw: bytes) -> bytes:
        opcode = raw[0]
        if opcode == 0x10:
            start = struct.unpack_from("<H", raw, 1)[0]
            if start == 1:
                entry = struct.pack("<HH", SERVICE_START, SERVICE_END) + SERVICE_UUID.to_pdu_bytes()
                return bytes([0x11, len(entry)]) + entry
            return _error(0x10, start)
        if opcode == 0x06:
            start = struct.unpack_from("<H", raw, 1)[0]
            if start == 1:
                return bytes([0x07]) + struct.pack("<HH", SERVICE_START, SERVICE_END)
            return _error(0x06, start)
        if opcode == 0x08:
            start = struct.unpack_from("<H", raw, 1)[0]
            if start == SERVICE_START:
                entry = struct.pack("<HBH", DECL_HANDLE, PROP_READ, VALUE_HANDLE)
                return bytes([0x09, 7]) + entry + CHAR_UUID.to_pdu_bytes()
            return _error(0x08, start)
        raise AssertionError(f"unexpected request {raw.hex()}")

    channel = FakeChannel(handler)
    with pytest.raises(AssertionError, match="mandatory characteristic"):
        await run_service_ggit(
            channel,
            SERVICE_UUID,
            mandatory_characteristics=(UUID.from_16_bits(0x2A29),),
        )
