"""Focused tests for shared GGIT procedures not exercised by DIS reads."""

import struct

import pytest
from bumble import att
from bumble.core import UUID

from ble_common.ggit import (
    PROP_READ,
    PROP_WRITE,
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
        self.commands: list[bytes] = []

    async def request(self, request):
        raw = bytes(request)
        self.requests.append(raw)
        return self.handler(raw)

    async def command(self, command):
        self.commands.append(bytes(command))


def _error(request_opcode: int, handle: int) -> bytes:
    return bytes([0x01, request_opcode]) + struct.pack("<H", handle) + bytes([0x0A])


def _characteristic_handler(*, extra_uuid_entry=False, initial_value=b"0123456789"):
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
                    entry = struct.pack("<HBH", DECL_HANDLE, PROP_READ | PROP_WRITE, VALUE_HANDLE)
                    return bytes([0x09, 7]) + entry + CHAR_UUID.to_pdu_bytes()
                return _error(0x08, start)
            if extra_uuid_entry:
                entry = struct.pack("<H", DECL_HANDLE) + state["value"]
                correct = struct.pack("<H", VALUE_HANDLE) + state["value"]
                return bytes([0x09, 2 + len(state["value"])]) + entry + correct
            return bytes([0x09, 2 + len(state["value"])]) + struct.pack("<H", VALUE_HANDLE) + state["value"]
        if opcode == 0x04:
            return _error(0x04, struct.unpack_from("<H", raw, 1)[0])
        if opcode == 0x0A:
            handle = struct.unpack_from("<H", raw, 1)[0]
            if handle == VALUE_HANDLE:
                return bytes([0x0B]) + state["value"]
            return _error(0x0A, handle)
        if opcode == 0x12:
            handle = struct.unpack_from("<H", raw, 1)[0]
            state["value"] = raw[3:]
            return b"\x13"
        if opcode == 0x16:
            return bytes([0x17]) + raw[1:]
        if opcode == 0x18:
            return b"\x19"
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
async def test_skip_write_keeps_fixed_length_reads():
    value = b"0123456789"
    channel = FakeChannel(_characteristic_handler(initial_value=value))
    spec = CharacteristicSpec(
        uuid=CHAR_UUID,
        properties=PROP_READ | PROP_WRITE,
        value_length=10,
        skip_write=True,
    )
    results = await run_characteristic_ggit(channel, SERVICE_UUID, spec)
    assert results[0].value == value
    assert all(raw[0] not in (0x12, 0x52, 0x16, 0x18) for raw in channel.requests)


@pytest.mark.asyncio
async def test_skip_read_still_allows_writes():
    channel = FakeChannel(_characteristic_handler())
    spec = CharacteristicSpec(
        uuid=CHAR_UUID,
        properties=PROP_READ | PROP_WRITE,
        value_length=10,
        skip_read=True,
        write_value=b"12345",
    )
    results = await run_characteristic_ggit(channel, SERVICE_UUID, spec)
    assert results[0].value is None
    assert results[0].write_readback == b"12345"
    assert [raw[0] for raw in channel.requests].count(0x12) == 1


@pytest.mark.parametrize(
    ("write_value", "expected_opcodes"),
    [
        (b"12345", [0x12]),
        (bytes(range(30)), [0x16, 0x16, 0x18]),
    ],
)
@pytest.mark.asyncio
async def test_write_selects_short_or_long_procedure(write_value, expected_opcodes):
    channel = FakeChannel(_characteristic_handler(initial_value=write_value))
    spec = CharacteristicSpec(
        uuid=CHAR_UUID,
        properties=PROP_READ | PROP_WRITE,
        skip_read=True,
        write_value=write_value,
    )
    await run_characteristic_ggit(channel, SERVICE_UUID, spec)
    write_requests = [raw for raw in channel.requests if raw[0] in (0x12, 0x16, 0x18)]
    assert [raw[0] for raw in write_requests] == expected_opcodes
    if expected_opcodes == [0x16, 0x16, 0x18]:
        assert [struct.unpack_from("<H", raw, 3)[0] for raw in write_requests[:2]] == [0, 18]


@pytest.mark.asyncio
async def test_extra_read_by_type_entry_is_rejected():
    channel = FakeChannel(_characteristic_handler(extra_uuid_entry=True, initial_value=b"12345678"))
    spec = CharacteristicSpec(uuid=CHAR_UUID, properties=PROP_READ | PROP_WRITE, value_length=8)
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
