"""Generic GATT Integrated Test procedures from GATT.TS.p26 §6.3."""

from __future__ import annotations

import asyncio
import struct
import time
from dataclasses import dataclass, replace
from typing import Callable

from bumble import att
from bumble.core import UUID

PROP_BROADCAST = 0x01
PROP_READ = 0x02
PROP_WRITE = 0x08
PROP_NOTIFY = 0x10
PROP_INDICATE = 0x20

PRIMARY_SERVICE = UUID.from_16_bits(0x2800)
SECONDARY_SERVICE = UUID.from_16_bits(0x2801)
CHARACTERISTIC_DECLARATION = UUID.from_16_bits(0x2803)
CCCD = UUID.from_16_bits(0x2902)
SCCD = UUID.from_16_bits(0x2903)
ATTRIBUTE_NOT_FOUND = 0x0A


def uuid_forms(uuid: UUID) -> list[UUID]:
    """Return the 16-bit UUID and a distinct 128-bit form, or just the 128-bit UUID."""
    if len(uuid.uuid_bytes) == 2:
        return [uuid, UUID(uuid.uuid_128_bytes[::-1].hex())]
    return [uuid]


class AttChannel:
    """Raw ATT request/response exchange over one Bumble connection."""

    def __init__(self, connection):
        self._client = connection.gatt_client
        self.notifications: asyncio.Queue[tuple[int, bytes]] = asyncio.Queue()
        self.indications: asyncio.Queue[tuple[int, bytes]] = asyncio.Queue()
        self.events: asyncio.Queue[tuple[float, str, int, bytes]] = asyncio.Queue()
        self._forward_pdu = self._client.on_gatt_pdu
        self._client.on_gatt_pdu = self._on_gatt_pdu

    def _on_gatt_pdu(self, pdu) -> None:
        if isinstance(pdu, att.ATT_Handle_Value_Notification):
            event = (pdu.attribute_handle, pdu.attribute_value)
            self.notifications.put_nowait(event)
            self.events.put_nowait((time.monotonic(), "notification", *event))
        elif isinstance(pdu, att.ATT_Handle_Value_Indication):
            event = (pdu.attribute_handle, pdu.attribute_value)
            self.indications.put_nowait(event)
            self.events.put_nowait((time.monotonic(), "indication", *event))
        self._forward_pdu(pdu)

    @property
    def mtu(self) -> int:
        return self._client.mtu

    async def next_notification(self, timeout: float = 5) -> tuple[int, bytes]:
        return await asyncio.wait_for(self.notifications.get(), timeout)

    async def next_indication(self, timeout: float = 5) -> tuple[int, bytes]:
        return await asyncio.wait_for(self.indications.get(), timeout)

    async def next_event(self, timeout: float = 5) -> tuple[str, int, bytes]:
        _, kind, handle, value = await self.next_event_timed(timeout)
        return kind, handle, value

    async def next_event_timed(self, timeout: float = 5) -> tuple[float, str, int, bytes]:
        return await asyncio.wait_for(self.events.get(), timeout)

    async def request(self, request: att.ATT_PDU) -> bytes:
        encoded = bytes(request)
        assert len(encoded) <= self.mtu, f"{request.name} is {len(encoded)} octets, above ATT MTU {self.mtu}"
        response = bytes(await self._client.send_request(request))
        assert (
            len(response) <= self.mtu
        ), f"{request.name} response is {len(response)} octets, above ATT MTU {self.mtu}"
        return response


@dataclass(frozen=True)
class ServiceInstance:
    uuid: UUID
    uuid_bytes: bytes
    start_handle: int
    end_handle: int


@dataclass(frozen=True)
class CharacteristicDeclaration:
    declaration_handle: int
    value_handle: int
    properties: int
    uuid: UUID
    uuid_bytes: bytes
    end_handle: int


@dataclass(frozen=True)
class Descriptor:
    handle: int
    uuid: UUID
    uuid_bytes: bytes
    value: bytes | None = None


@dataclass(frozen=True)
class CharacteristicSpec:
    uuid: UUID
    properties: int
    value_length: int | None = None
    skip_read: bool = False
    unique: bool = True
    volatile: bool = False
    validate_value: Callable[[bytes], None] | None = None


@dataclass(frozen=True)
class CharacteristicResult:
    declaration: CharacteristicDeclaration
    descriptors: list[Descriptor]
    value: bytes | None
    short_value: bytes | None
    uuid_values: list[bytes]
    long_value: bytes | None


@dataclass(frozen=True)
class ServiceResult:
    instances: list[ServiceInstance]
    discovered_ranges: list[tuple[int, int]]
    characteristics: list[CharacteristicDeclaration]


@dataclass(frozen=True)
class LocatedCharacteristic:
    declaration: CharacteristicDeclaration
    descriptors: list[Descriptor]


def _parse_error(raw: bytes) -> tuple[int, int, int] | None:
    if not raw or raw[0] != 0x01:
        return None
    assert len(raw) == 5, f"malformed ATT Error Response: {raw.hex()}"
    return raw[1], struct.unpack_from("<H", raw, 2)[0], raw[4]


def _require_error(raw: bytes, request_opcode: int, error_code: int) -> None:
    error = _parse_error(raw)
    assert error is not None, f"expected ATT Error Response, got {raw.hex()}"
    got_opcode, _, got_code = error
    assert got_opcode == request_opcode, (
        f"ATT Error Response names request opcode 0x{got_opcode:02x}, "
        f"expected 0x{request_opcode:02x}"
    )
    assert got_code == error_code, (
        f"ATT Error Response code is 0x{got_code:02x}, expected 0x{error_code:02x}"
    )


def _require_response(raw: bytes, opcode: int, name: str) -> None:
    assert _parse_error(raw) is None, f"{name} failed with ATT Error Response {raw.hex()}"
    assert raw and raw[0] == opcode, f"expected {name} (0x{opcode:02x}), got {raw.hex()}"


async def _read_pages(
    channel: AttChannel,
    start: int,
    end: int,
    build_request: Callable[[int], att.ATT_PDU],
    opcode: int,
    name: str,
    parse_page: Callable[[bytes, int, int], list],
    request_opcode: int,
    last_handle: Callable[[list], int],
):
    entries = []
    cursor = start
    while cursor <= end:
        raw = await channel.request(build_request(cursor))
        if _parse_error(raw):
            _require_error(raw, request_opcode, ATTRIBUTE_NOT_FOUND)
            break
        _require_response(raw, opcode, name)
        page = parse_page(raw, cursor, end)
        assert page, f"{name} has no entries: {raw.hex()}"
        entries.extend(page)
        last = last_handle(page)
        assert last >= cursor, f"{name} did not advance past 0x{cursor:04x}"
        if last >= end:
            break
        cursor = last + 1
    return entries


async def discover_all_primary_services(channel: AttChannel) -> list[ServiceInstance]:
    """GATT/SR/GAD/BV-01-C: discover all primary services."""

    def parse_page(raw: bytes, start: int, end: int) -> list[ServiceInstance]:
        _require_response(raw, 0x11, "Read By Group Type Response")
        assert len(raw) >= 2, f"malformed Read By Group Type Response: {raw.hex()}"
        length = raw[1]
        assert length in (6, 20), f"unexpected Read By Group Type entry length {length}"
        data = raw[2:]
        assert len(data) > 0 and len(data) % length == 0, (
            f"Read By Group Type Response has incomplete entries: {raw.hex()}"
        )
        page = []
        previous_end = 0
        for offset in range(0, len(data), length):
            start_handle, end_handle = struct.unpack_from("<HH", data, offset)
            uuid_bytes = data[offset + 4 : offset + length]
            assert start_handle >= start, f"service handle 0x{start_handle:04x} is below requested 0x{start:04x}"
            assert start_handle <= end <= 0xFFFF and start_handle <= end_handle, (
                f"service range 0x{start_handle:04x}-0x{end_handle:04x} is invalid"
            )
            assert start_handle > previous_end, "service handle ranges are not in ascending order"
            page.append(
                ServiceInstance(
                    uuid=UUID.from_bytes(uuid_bytes),
                    uuid_bytes=uuid_bytes,
                    start_handle=start_handle,
                    end_handle=end_handle,
                )
            )
            previous_end = end_handle
        return page

    return await _read_pages(
        channel,
        0x0001,
        0xFFFF,
        lambda start: att.ATT_Read_By_Group_Type_Request(start, 0xFFFF, PRIMARY_SERVICE),
        0x11,
        "Read By Group Type Response",
        parse_page,
        0x10,
        lambda page: page[-1].end_handle,
    )


async def discover_primary_services_by_uuid(
    channel: AttChannel, service_uuid: UUID
) -> list[tuple[int, int]]:
    """GATT/SR/GAD/BV-02-C: discover primary services by service UUID."""
    value = service_uuid.to_pdu_bytes()

    def parse_page(raw: bytes, start: int, end: int) -> list[tuple[int, int]]:
        _require_response(raw, 0x07, "Find By Type Value Response")
        assert len(raw) >= 5 and (len(raw) - 1) % 4 == 0, (
            f"malformed Find By Type Value Response: {raw.hex()}"
        )
        page = []
        previous_end = 0
        for offset in range(1, len(raw), 4):
            start_handle, end_handle = struct.unpack_from("<HH", raw, offset)
            assert start_handle >= start, f"service handle 0x{start_handle:04x} is below requested 0x{start:04x}"
            assert start_handle <= end <= 0xFFFF and start_handle <= end_handle, (
                f"service range 0x{start_handle:04x}-0x{end_handle:04x} is invalid"
            )
            assert start_handle > previous_end, "service handle ranges are not in ascending order"
            page.append((start_handle, end_handle))
            previous_end = end_handle
        return page

    return await _read_pages(
        channel,
        0x0001,
        0xFFFF,
        lambda start: att.ATT_Find_By_Type_Value_Request(start, 0xFFFF, PRIMARY_SERVICE, value),
        0x07,
        "Find By Type Value Response",
        parse_page,
        0x06,
        lambda page: page[-1][1],
    )


async def discover_characteristics(
    channel: AttChannel, service_start: int, service_end: int
) -> list[CharacteristicDeclaration]:
    """GATT/SR/GAD/BV-04-C and BV-05-C: read characteristic declarations in a service."""

    def parse_page(raw: bytes, start: int, end: int) -> list[CharacteristicDeclaration]:
        _require_response(raw, 0x09, "Read By Type Response")
        assert len(raw) >= 2, f"malformed Read By Type Response: {raw.hex()}"
        length = raw[1]
        assert length in (7, 21), f"unexpected characteristic entry length {length}"
        data = raw[2:]
        assert len(data) > 0 and len(data) % length == 0, (
            f"Read By Type Response has incomplete entries: {raw.hex()}"
        )
        page = []
        previous_handle = 0
        for offset in range(0, len(data), length):
            declaration_handle = struct.unpack_from("<H", data, offset)[0]
            entry = data[offset + 2 : offset + length]
            properties = entry[0]
            value_handle = struct.unpack_from("<H", entry, 1)[0]
            uuid_bytes = entry[3:]
            assert declaration_handle >= start, (
                f"characteristic handle 0x{declaration_handle:04x} is below requested 0x{start:04x}"
            )
            assert declaration_handle <= end, (
                f"characteristic handle 0x{declaration_handle:04x} is above range end 0x{end:04x}"
            )
            assert declaration_handle > previous_handle, "characteristic handles are not in ascending order"
            assert value_handle > declaration_handle, "characteristic value handle does not follow its declaration"
            page.append(
                CharacteristicDeclaration(
                    declaration_handle=declaration_handle,
                    value_handle=value_handle,
                    properties=properties,
                    uuid=UUID.from_bytes(uuid_bytes),
                    uuid_bytes=uuid_bytes,
                    end_handle=0,
                )
            )
            previous_handle = declaration_handle
        return page

    declarations = await _read_pages(
        channel,
        service_start,
        service_end,
        lambda start: att.ATT_Read_By_Type_Request(start, service_end, CHARACTERISTIC_DECLARATION),
        0x09,
        "Read By Type Response",
        parse_page,
        0x08,
        lambda page: page[-1].declaration_handle,
    )
    result = []
    for index, declaration in enumerate(declarations):
        next_handle = (
            declarations[index + 1].declaration_handle
            if index + 1 < len(declarations)
            else service_end + 1
        )
        end_handle = next_handle - 1
        assert end_handle >= declaration.value_handle, (
            f"characteristic range ends at 0x{end_handle:04x} before value handle 0x{declaration.value_handle:04x}"
        )
        result.append(replace(declaration, end_handle=end_handle))
    return result


async def discover_descriptors(
    channel: AttChannel, start_handle: int, end_handle: int
) -> list[Descriptor]:
    """GATT/SR/GAD/BV-06-C: discover all descriptors in a characteristic range."""
    if start_handle > end_handle:
        return []

    def parse_page(raw: bytes, start: int, end: int) -> list[Descriptor]:
        _require_response(raw, 0x05, "Find Information Response")
        assert len(raw) >= 3, f"malformed Find Information Response: {raw.hex()}"
        uuid_format = raw[1]
        assert uuid_format in (1, 2), f"unexpected Find Information format {uuid_format}"
        uuid_size = 2 if uuid_format == 1 else 16
        entry_size = 2 + uuid_size
        data = raw[2:]
        assert len(data) > 0 and len(data) % entry_size == 0, (
            f"Find Information Response has incomplete entries: {raw.hex()}"
        )
        page = []
        previous_handle = 0
        for offset in range(0, len(data), entry_size):
            handle = struct.unpack_from("<H", data, offset)[0]
            uuid_bytes = data[offset + 2 : offset + entry_size]
            assert handle >= start, f"descriptor handle 0x{handle:04x} is below requested 0x{start:04x}"
            assert handle <= end, f"descriptor handle 0x{handle:04x} is above range end 0x{end:04x}"
            assert handle > previous_handle, "descriptor handles are not in ascending order"
            page.append(Descriptor(handle=handle, uuid=UUID.from_bytes(uuid_bytes), uuid_bytes=uuid_bytes))
            previous_handle = handle
        return page

    return await _read_pages(
        channel,
        start_handle,
        end_handle,
        lambda start: att.ATT_Find_Information_Request(start, end_handle),
        0x05,
        "Find Information Response",
        parse_page,
        0x04,
        lambda page: page[-1].handle,
    )


async def read_attribute(channel: AttChannel, handle: int) -> bytes:
    """GATT/SR/GAR/BV-01-C and BV-06-C: read an attribute by handle."""
    raw = await channel.request(att.ATT_Read_Request(handle))
    assert _parse_error(raw) is None, f"Read Request for handle 0x{handle:04x} failed: {raw.hex()}"
    _require_response(raw, 0x0B, "Read Response")
    return raw[1:]


async def read_by_type_uuid(
    channel: AttChannel, start_handle: int, end_handle: int, uuid: UUID
) -> list[tuple[int, bytes]]:
    """GATT/SR/GAR/BV-03-C: read attributes with a given characteristic UUID."""
    raw = await channel.request(att.ATT_Read_By_Type_Request(start_handle, end_handle, uuid))
    if _parse_error(raw):
        _require_error(raw, 0x08, ATTRIBUTE_NOT_FOUND)
        return []
    _require_response(raw, 0x09, "Read By Type Response")
    assert len(raw) >= 2, f"malformed Read By Type Response: {raw.hex()}"
    length = raw[1]
    assert length >= 3, f"unexpected Read By Type entry length {length}"
    data = raw[2:]
    assert len(data) > 0 and len(data) % length == 0, (
        f"Read By Type Response has incomplete entries: {raw.hex()}"
    )
    entries = []
    previous_handle = 0
    for offset in range(0, len(data), length):
        handle = struct.unpack_from("<H", data, offset)[0]
        value = data[offset + 2 : offset + length]
        assert start_handle <= handle <= end_handle, (
            f"Read By Type handle 0x{handle:04x} is outside 0x{start_handle:04x}-0x{end_handle:04x}"
        )
        assert handle > previous_handle, "Read By Type handles are not in ascending order"
        entries.append((handle, value))
        previous_handle = handle
    return entries


async def read_long_value(channel: AttChannel, handle: int) -> bytes:
    """GATT/SR/GAR/BV-04-C: read a characteristic value with Read Blob requests."""
    offset = 0
    parts: list[bytes] = []
    while offset <= 0xFFFF:
        raw = await channel.request(att.ATT_Read_Blob_Request(handle, offset))
        assert _parse_error(raw) is None, f"Read Blob Request failed: {raw.hex()}"
        _require_response(raw, 0x0D, "Read Blob Response")
        part = raw[1:]
        if not part:
            break
        parts.append(part)
        offset += len(part)
        if len(part) < channel.mtu - 1:
            break
    return b"".join(parts)


async def write_characteristic_value(channel: AttChannel, handle: int, value: bytes) -> None:
    """Write an attribute with Write Request and check the Write Response."""
    assert len(value) <= channel.mtu - 3, (
        f"Write Request value is {len(value)} octets, above ATT_MTU-3 {channel.mtu - 3}"
    )
    raw = await channel.request(att.ATT_Write_Request(handle, value))
    assert _parse_error(raw) is None, f"Write Request failed: {raw.hex()}"
    assert raw == b"\x13", f"expected Write Response (0x13), got {raw.hex()}"


async def find_single_characteristic(
    channel: AttChannel, service_uuid: UUID, characteristic_uuid: UUID
) -> LocatedCharacteristic:
    """Find one characteristic in a service and fail if it is missing or duplicated."""
    located = await find_characteristic(channel, service_uuid, characteristic_uuid)
    assert len(located) == 1, (
        f"expected one {characteristic_uuid.to_hex_str()} characteristic, found {len(located)}"
    )
    return located[0]


def cccd_handle(located: LocatedCharacteristic) -> int:
    """Return the handle of the single CCCD descriptor of a located characteristic."""
    handles = [descriptor.handle for descriptor in located.descriptors if descriptor.uuid == CCCD]
    assert len(handles) == 1, (
        f"expected one CCCD descriptor for {located.declaration.uuid.to_hex_str()}, found {len(handles)}"
    )
    return handles[0]


async def configure_cccd(channel: AttChannel, located: LocatedCharacteristic, value: bytes) -> tuple[bytes, bytes]:
    """Disable a CCCD, read it, write the test value and read it back."""
    handle = cccd_handle(located)
    await write_characteristic_value(channel, handle, b"\x00\x00")
    disabled = await read_attribute(channel, handle)
    await write_characteristic_value(channel, handle, value)
    enabled = await read_attribute(channel, handle)
    return disabled, enabled


async def find_primary_service_instances(
    channel: AttChannel, service_uuid: UUID
) -> list[tuple[int, int]]:
    """Find primary service handle ranges with 16-bit and 128-bit UUID forms."""
    results = [await discover_primary_services_by_uuid(channel, form) for form in uuid_forms(service_uuid)]
    assert results[0] == results[1] if len(results) == 2 else True, (
        f"service discovery with 16-bit and 128-bit UUID forms differs: {results[0]} vs {results[1]}"
    )
    return results[0]


async def find_characteristic(
    channel: AttChannel, service_uuid: UUID, characteristic_uuid: UUID
) -> list[LocatedCharacteristic]:
    """Find characteristic declarations and their descriptors in a service."""
    ranges = await find_primary_service_instances(channel, service_uuid)
    assert ranges, f"service {service_uuid.to_hex_str()} was not found by service UUID discovery"
    results: list[LocatedCharacteristic] = []
    for start_handle, end_handle in ranges:
        for declaration in await discover_characteristics(channel, start_handle, end_handle):
            if declaration.uuid != characteristic_uuid:
                continue
            descriptors = await discover_descriptors(
                channel, declaration.value_handle + 1, declaration.end_handle
            )
            results.append(LocatedCharacteristic(declaration=declaration, descriptors=descriptors))
    assert results, (
        f"characteristic {characteristic_uuid.to_hex_str()} was not found in service {service_uuid.to_hex_str()}"
    )
    return results


async def run_service_ggit(
    channel: AttChannel,
    service_uuid: UUID,
    unique: bool = True,
    mandatory_characteristics: tuple[UUID, ...] = (),
) -> ServiceResult:
    """Execute SGGIT/SER (GATT.TS.p26 §6.3.1) for a primary service."""
    discovered = await discover_all_primary_services(channel)
    instances = [service for service in discovered if service.uuid == service_uuid]
    assert instances, f"service {service_uuid.to_hex_str()} was not returned by primary service discovery"
    if unique:
        assert len(instances) == 1, (
            f"service {service_uuid.to_hex_str()} has {len(instances)} instances, expected one"
        )
    ranges = await find_primary_service_instances(channel, service_uuid)
    assert ranges, f"service {service_uuid.to_hex_str()} was not found by service UUID discovery"
    if unique:
        assert len(ranges) == 1, (
            f"service {service_uuid.to_hex_str()} returned {len(ranges)} handle ranges, expected one"
        )
    expected_ranges = [(service.start_handle, service.end_handle) for service in instances]
    assert ranges == expected_ranges, f"service discovery by UUID returned {ranges}, expected {expected_ranges}"
    characteristics: list[CharacteristicDeclaration] = []
    for service in instances:
        declarations = await discover_characteristics(channel, service.start_handle, service.end_handle)
        for mandatory in mandatory_characteristics:
            assert any(declaration.uuid == mandatory for declaration in declarations), (
                f"mandatory characteristic {mandatory.to_hex_str()} is missing"
            )
        characteristics.extend(declarations)
    return ServiceResult(instances=instances, discovered_ranges=ranges, characteristics=characteristics)


async def _verify_characteristic(
    channel: AttChannel,
    declaration: CharacteristicDeclaration,
    spec: CharacteristicSpec,
) -> CharacteristicResult:
    descriptors = await discover_descriptors(channel, declaration.value_handle + 1, declaration.end_handle)
    descriptor_uuids = {descriptor.uuid for descriptor in descriptors}
    if declaration.properties & (PROP_NOTIFY | PROP_INDICATE):
        assert CCCD in descriptor_uuids, (
            f"characteristic {spec.uuid.to_hex_str()} supports notifications or indications without a CCCD"
        )
    if declaration.properties & PROP_BROADCAST:
        assert SCCD in descriptor_uuids, (
            f"characteristic {spec.uuid.to_hex_str()} supports broadcast without an SCCD"
        )
    read_descriptors = []
    for descriptor in descriptors:
        if descriptor.uuid in (CCCD, SCCD):
            value = await read_attribute(channel, descriptor.handle)
            read_descriptors.append(replace(descriptor, value=value))
        else:
            read_descriptors.append(descriptor)

    value = None
    short_value = None
    uuid_values: list[bytes] = []
    long_value = None
    read_enabled = not spec.skip_read and bool(declaration.properties & PROP_READ)
    if read_enabled:
        if spec.value_length is None or isinstance(spec.value_length, int):
            short_value = await read_attribute(channel, declaration.value_handle)
        uuid_widths = uuid_forms(spec.uuid)
        for form in uuid_widths:
            entries = await read_by_type_uuid(
                channel, declaration.declaration_handle, declaration.end_handle, form
            )
            assert len(entries) == 1 and entries[0][0] == declaration.value_handle, (
                f"Read using {form.to_hex_str()} returned {entries}, "
                f"expected one value at handle 0x{declaration.value_handle:04x}"
            )
            uuid_values.append(entries[0][1])
        if spec.value_length is None or spec.value_length > channel.mtu - 1:
            long_value = await read_long_value(channel, declaration.value_handle)
        value = long_value if long_value is not None else short_value
        assert value is not None, "characteristic value was not read"
        if isinstance(spec.value_length, int):
            expected_short = min(spec.value_length, channel.mtu - 1)
            assert len(short_value) == expected_short, (
                f"Read Response returned {len(short_value)} octets, expected {expected_short}"
            )
            max_uuid_value = min(channel.mtu - 4, 253)
            expected_uuid = min(spec.value_length, max_uuid_value)
            for returned in uuid_values:
                assert len(returned) == expected_uuid, (
                    f"Read using Characteristic UUID returned {len(returned)} octets, expected {expected_uuid}"
                )
            if long_value is not None:
                assert len(long_value) == spec.value_length, (
                    f"Read Long returned {len(long_value)} octets, expected {spec.value_length}"
                )
        if spec.validate_value is not None:
            spec.validate_value(value)
        if not spec.volatile:
            short_prefix = value[: min(len(value), channel.mtu - 1)]
            assert short_value == short_prefix, (
                f"Read Response value {short_value.hex()} does not match expected {short_prefix.hex()}"
            )
            max_uuid_value = min(channel.mtu - 4, 253)
            uuid_prefix = value[: min(len(value), max_uuid_value)]
            for form, returned in zip(uuid_widths, uuid_values):
                assert returned == uuid_prefix, (
                    f"Read using {form.to_hex_str()} returned {returned.hex()}, expected {uuid_prefix.hex()}"
                )

    return CharacteristicResult(
        declaration=declaration,
        descriptors=read_descriptors,
        value=value,
        short_value=short_value,
        uuid_values=uuid_values,
        long_value=long_value,
    )


async def run_characteristic_ggit(
    channel: AttChannel,
    service_uuid: UUID,
    spec: CharacteristicSpec,
) -> list[CharacteristicResult]:
    """Execute SGGIT/CHA (GATT.TS.p26 §6.3.2) for a characteristic in a service.

    Write steps 6-7 are not implemented: every applicable writable row in the pinned
    suites (DIS, BAS and CTS) specifies Skip or Skip-Write. Add the write steps before
    accepting a row that requires a write.
    """
    service_ranges = await find_primary_service_instances(channel, service_uuid)
    assert service_ranges, f"service {service_uuid.to_hex_str()} was not found by service UUID discovery"
    declarations: list[CharacteristicDeclaration] = []
    for start_handle, end_handle in service_ranges:
        declarations.extend(await discover_characteristics(channel, start_handle, end_handle))
    matching = [declaration for declaration in declarations if declaration.uuid == spec.uuid]
    assert matching, f"characteristic {spec.uuid.to_hex_str()} was not found in service {service_uuid.to_hex_str()}"
    if spec.unique:
        assert len(matching) == 1, (
            f"characteristic {spec.uuid.to_hex_str()} has {len(matching)} instances, expected one"
        )
    for declaration in matching:
        assert declaration.properties == spec.properties, (
            f"characteristic {spec.uuid.to_hex_str()} has properties 0x{declaration.properties:02x}, "
            f"expected 0x{spec.properties:02x}"
        )
    return [await _verify_characteristic(channel, declaration, spec) for declaration in matching]
