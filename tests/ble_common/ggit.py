"""Generic GATT Integrated Test procedures from GATT.TS.p26 §6.3."""

from __future__ import annotations

import struct
from dataclasses import dataclass, replace
from typing import Callable

from bumble import att
from bumble.core import UUID

PROP_BROADCAST = 0x01
PROP_READ = 0x02
PROP_WRITE_WITHOUT_RESPONSE = 0x04
PROP_WRITE = 0x08
PROP_NOTIFY = 0x10
PROP_INDICATE = 0x20
PROP_SIGNED_WRITE = 0x40
PROP_EXTENDED = 0x80

PRIMARY_SERVICE = UUID.from_16_bits(0x2800)
SECONDARY_SERVICE = UUID.from_16_bits(0x2801)
CHARACTERISTIC_DECLARATION = UUID.from_16_bits(0x2803)
CCCD = UUID.from_16_bits(0x2902)
SCCD = UUID.from_16_bits(0x2903)

ATTRIBUTE_NOT_FOUND = 0x0A


def require(condition: bool, message: str) -> None:
    if not condition:
        raise AssertionError(message)


def uuid_forms(uuid: UUID) -> list[UUID]:
    """Return the 16-bit UUID and its 128-bit form, or just the 128-bit UUID."""
    if len(uuid.uuid_bytes) == 2:
        return [uuid, UUID.from_bytes(uuid.uuid_128_bytes)]
    return [uuid]


class AttChannel:
    """Raw ATT request/response exchange over one Bumble connection."""

    def __init__(self, connection):
        self._client = connection.gatt_client
        self.trace: list[tuple[bytes, bytes]] = []

    @property
    def mtu(self) -> int:
        return self._client.mtu

    async def request(self, request: att.ATT_PDU) -> bytes:
        encoded = bytes(request)
        require(
            len(encoded) <= self.mtu,
            f"{request.name} is {len(encoded)} octets, above ATT MTU {self.mtu}",
        )
        response = bytes(await self._client.send_request(request))
        require(
            len(response) <= self.mtu,
            f"{request.name} response is {len(response)} octets, above ATT MTU {self.mtu}",
        )
        self.trace.append((encoded, response))
        return response

    async def command(self, command: att.ATT_PDU) -> None:
        encoded = bytes(command)
        require(
            len(encoded) <= self.mtu,
            f"{command.name} is {len(encoded)} octets, above ATT MTU {self.mtu}",
        )
        await self._client.send_command(command)
        self.trace.append((encoded, b""))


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
    value_length: int | str
    unique: bool = True
    descriptors: tuple[UUID, ...] = ()
    reserved_bits: tuple[tuple[int, int, str], ...] = ()
    validate_value: Callable[[bytes], None] | None = None
    write_value: bytes | None = None
    exact_properties: bool = True


@dataclass(frozen=True)
class CharacteristicResult:
    declaration: CharacteristicDeclaration
    descriptors: list[Descriptor]
    value: bytes | None
    short_value: bytes | None
    uuid_values: list[bytes]
    long_value: bytes | None
    write_readback: bytes | None


@dataclass(frozen=True)
class ServiceResult:
    instances: list[ServiceInstance]
    discovered_ranges: list[tuple[int, int]]
    characteristics: list[CharacteristicDeclaration]


def _parse_error(raw: bytes) -> tuple[int, int, int] | None:
    if not raw or raw[0] != 0x01:
        return None
    require(len(raw) == 5, f"malformed ATT Error Response: {raw.hex()}")
    request_opcode = raw[1]
    handle = struct.unpack_from("<H", raw, 2)[0]
    error_code = raw[4]
    return request_opcode, handle, error_code


def _require_error(raw: bytes, request_opcode: int, error_code: int | None = None) -> tuple[int, int]:
    error = _parse_error(raw)
    require(error is not None, f"expected ATT Error Response, got {raw.hex()}")
    got_opcode, handle, got_code = error
    require(
        got_opcode == request_opcode,
        f"ATT Error Response names request opcode 0x{got_opcode:02x}, expected 0x{request_opcode:02x}",
    )
    if error_code is not None:
        require(
            got_code == error_code,
            f"ATT Error Response code is 0x{got_code:02x}, expected 0x{error_code:02x}",
        )
    return handle, got_code


def _require_response(raw: bytes, opcode: int, name: str) -> None:
    error = _parse_error(raw)
    require(error is None, f"{name} failed with ATT Error Response {raw.hex()}")
    require(raw and raw[0] == opcode, f"expected {name} (0x{opcode:02x}), got {raw.hex()}")


async def discover_all_primary_services(channel: AttChannel) -> list[ServiceInstance]:
    """GATT/SR/GAD/BV-01-C: discover all primary services."""
    services: list[ServiceInstance] = []
    start = 0x0001
    for _ in range(0x10000):
        raw = await channel.request(
            att.ATT_Read_By_Group_Type_Request(start, 0xFFFF, PRIMARY_SERVICE)
        )
        if _parse_error(raw):
            _require_error(raw, 0x10, ATTRIBUTE_NOT_FOUND)
            break
        _require_response(raw, 0x11, "Read By Group Type Response")
        require(len(raw) >= 2, f"malformed Read By Group Type Response: {raw.hex()}")
        length = raw[1]
        require(length in (6, 20), f"unexpected Read By Group Type entry length {length}")
        data = raw[2:]
        require(
            len(data) > 0 and len(data) % length == 0,
            f"Read By Group Type Response has incomplete entries: {raw.hex()}",
        )
        previous_end = 0
        last_end = 0
        for offset in range(0, len(data), length):
            start_handle, end_handle = struct.unpack_from("<HH", data, offset)
            uuid_bytes = data[offset + 4 : offset + length]
            require(
                start_handle >= start,
                f"service handle 0x{start_handle:04x} is below requested 0x{start:04x}",
            )
            require(
                start_handle <= end_handle,
                f"service range 0x{start_handle:04x}-0x{end_handle:04x} is inverted",
            )
            require(
                start_handle > previous_end,
                "service handle ranges are not in ascending order",
            )
            services.append(
                ServiceInstance(
                    uuid=UUID.from_bytes(uuid_bytes),
                    uuid_bytes=uuid_bytes,
                    start_handle=start_handle,
                    end_handle=end_handle,
                )
            )
            previous_end = end_handle
            last_end = end_handle
        if last_end == 0xFFFF:
            break
        start = last_end + 1
        require(start <= 0xFFFF, "service discovery moved past handle 0xffff")
    else:
        raise AssertionError("service discovery did not terminate")
    return services


async def discover_primary_services_by_uuid(
    channel: AttChannel, service_uuid: UUID
) -> list[tuple[int, int]]:
    """GATT/SR/GAD/BV-02-C: discover primary services by service UUID."""
    ranges: list[tuple[int, int]] = []
    start = 0x0001
    value = service_uuid.to_pdu_bytes()
    for _ in range(0x10000):
        raw = await channel.request(
            att.ATT_Find_By_Type_Value_Request(
                start, 0xFFFF, PRIMARY_SERVICE, value
            )
        )
        if _parse_error(raw):
            _require_error(raw, 0x06, ATTRIBUTE_NOT_FOUND)
            break
        _require_response(raw, 0x07, "Find By Type Value Response")
        require(
            len(raw) >= 5 and (len(raw) - 1) % 4 == 0,
            f"malformed Find By Type Value Response: {raw.hex()}",
        )
        previous_end = 0
        last_end = 0
        for offset in range(1, len(raw), 4):
            start_handle, end_handle = struct.unpack_from("<HH", raw, offset)
            require(
                start_handle >= start,
                f"service handle 0x{start_handle:04x} is below requested 0x{start:04x}",
            )
            require(
                start_handle <= end_handle,
                f"service range 0x{start_handle:04x}-0x{end_handle:04x} is inverted",
            )
            require(
                start_handle > previous_end,
                "service handle ranges are not in ascending order",
            )
            ranges.append((start_handle, end_handle))
            previous_end = end_handle
            last_end = end_handle
        if last_end == 0xFFFF:
            break
        start = last_end + 1
        require(start <= 0xFFFF, "service discovery moved past handle 0xffff")
    else:
        raise AssertionError("service discovery by UUID did not terminate")
    return ranges


async def discover_characteristics(
    channel: AttChannel, service_start: int, service_end: int
) -> list[CharacteristicDeclaration]:
    """GATT/SR/GAD/BV-04-C and BV-05-C: read characteristic declarations in a service."""
    declarations: list[CharacteristicDeclaration] = []
    start = service_start
    for _ in range(0x10000):
        if start > service_end:
            break
        raw = await channel.request(
            att.ATT_Read_By_Type_Request(start, service_end, CHARACTERISTIC_DECLARATION)
        )
        if _parse_error(raw):
            _require_error(raw, 0x08, ATTRIBUTE_NOT_FOUND)
            break
        _require_response(raw, 0x09, "Read By Type Response")
        require(len(raw) >= 2, f"malformed Read By Type Response: {raw.hex()}")
        length = raw[1]
        require(length in (7, 21), f"unexpected characteristic entry length {length}")
        data = raw[2:]
        require(
            len(data) > 0 and len(data) % length == 0,
            f"Read By Type Response has incomplete entries: {raw.hex()}",
        )
        previous_handle = 0
        last_handle = 0
        for offset in range(0, len(data), length):
            declaration_handle = struct.unpack_from("<H", data, offset)[0]
            entry = data[offset + 2 : offset + length]
            properties = entry[0]
            value_handle = struct.unpack_from("<H", entry, 1)[0]
            uuid_bytes = entry[3:]
            require(
                declaration_handle >= start,
                f"characteristic handle 0x{declaration_handle:04x} is below requested 0x{start:04x}",
            )
            require(
                declaration_handle <= service_end,
                f"characteristic handle 0x{declaration_handle:04x} is above service end 0x{service_end:04x}",
            )
            require(
                declaration_handle > previous_handle,
                "characteristic handles are not in ascending order",
            )
            require(
                value_handle > declaration_handle,
                "characteristic value handle does not follow its declaration",
            )
            declarations.append(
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
            last_handle = declaration_handle
        if last_handle == service_end:
            break
        start = last_handle + 1
        require(start <= service_end, "characteristic discovery moved past service end")
    else:
        raise AssertionError("characteristic discovery did not terminate")

    result: list[CharacteristicDeclaration] = []
    for index, declaration in enumerate(declarations):
        next_handle = (
            declarations[index + 1].declaration_handle
            if index + 1 < len(declarations)
            else service_end + 1
        )
        end_handle = next_handle - 1
        require(
            end_handle >= declaration.value_handle,
            f"characteristic range ends at 0x{end_handle:04x} before value handle 0x{declaration.value_handle:04x}",
        )
        result.append(replace(declaration, end_handle=end_handle))
    return result


async def discover_descriptors(
    channel: AttChannel, start_handle: int, end_handle: int
) -> list[Descriptor]:
    """GATT/SR/GAD/BV-06-C: discover all descriptors in a characteristic range."""
    if start_handle > end_handle:
        return []
    descriptors: list[Descriptor] = []
    start = start_handle
    for _ in range(0x10000):
        if start > end_handle:
            break
        raw = await channel.request(att.ATT_Find_Information_Request(start, end_handle))
        if _parse_error(raw):
            _require_error(raw, 0x04, ATTRIBUTE_NOT_FOUND)
            break
        _require_response(raw, 0x05, "Find Information Response")
        require(len(raw) >= 3, f"malformed Find Information Response: {raw.hex()}")
        uuid_format = raw[1]
        require(uuid_format in (1, 2), f"unexpected Find Information format {uuid_format}")
        uuid_size = 2 if uuid_format == 1 else 16
        entry_size = 2 + uuid_size
        data = raw[2:]
        require(
            len(data) > 0 and len(data) % entry_size == 0,
            f"Find Information Response has incomplete entries: {raw.hex()}",
        )
        previous_handle = 0
        last_handle = 0
        for offset in range(0, len(data), entry_size):
            handle = struct.unpack_from("<H", data, offset)[0]
            uuid_bytes = data[offset + 2 : offset + entry_size]
            require(
                handle >= start,
                f"descriptor handle 0x{handle:04x} is below requested 0x{start:04x}",
            )
            require(
                handle <= end_handle,
                f"descriptor handle 0x{handle:04x} is above range end 0x{end_handle:04x}",
            )
            require(
                handle > previous_handle,
                "descriptor handles are not in ascending order",
            )
            descriptors.append(
                Descriptor(
                    handle=handle,
                    uuid=UUID.from_bytes(uuid_bytes),
                    uuid_bytes=uuid_bytes,
                )
            )
            previous_handle = handle
            last_handle = handle
        if last_handle == end_handle:
            break
        start = last_handle + 1
        require(start <= end_handle, "descriptor discovery moved past range end")
    else:
        raise AssertionError("descriptor discovery did not terminate")
    return descriptors


async def read_attribute(channel: AttChannel, handle: int) -> bytes:
    """GATT/SR/GAR/BV-01-C and BV-06-C: read an attribute by handle."""
    raw = await channel.request(att.ATT_Read_Request(handle))
    error = _parse_error(raw)
    require(error is None, f"Read Request for handle 0x{handle:04x} failed: {raw.hex()}")
    _require_response(raw, 0x0B, "Read Response")
    value = raw[1:]
    require(
        len(value) <= channel.mtu - 1,
        f"Read Response has {len(value)} octets, above ATT_MTU-1 {channel.mtu - 1}",
    )
    return value


async def read_by_type_uuid(
    channel: AttChannel, start_handle: int, end_handle: int, uuid: UUID
) -> list[tuple[int, bytes]]:
    """GATT/SR/GAR/BV-03-C: read attributes with a given characteristic UUID."""
    raw = await channel.request(
        att.ATT_Read_By_Type_Request(start_handle, end_handle, uuid)
    )
    if _parse_error(raw):
        _require_error(raw, 0x08, ATTRIBUTE_NOT_FOUND)
        return []
    _require_response(raw, 0x09, "Read By Type Response")
    require(len(raw) >= 2, f"malformed Read By Type Response: {raw.hex()}")
    length = raw[1]
    require(length >= 3, f"unexpected Read By Type entry length {length}")
    data = raw[2:]
    require(
        len(data) > 0 and len(data) % length == 0,
        f"Read By Type Response has incomplete entries: {raw.hex()}",
    )
    entries: list[tuple[int, bytes]] = []
    previous_handle = 0
    for offset in range(0, len(data), length):
        handle = struct.unpack_from("<H", data, offset)[0]
        value = data[offset + 2 : offset + length]
        require(
            start_handle <= handle <= end_handle,
            f"Read By Type handle 0x{handle:04x} is outside 0x{start_handle:04x}-0x{end_handle:04x}",
        )
        require(
            handle > previous_handle,
            "Read By Type handles are not in ascending order",
        )
        entries.append((handle, value))
        previous_handle = handle
    return entries


async def read_long_value(channel: AttChannel, handle: int) -> bytes:
    """GATT/SR/GAR/BV-04-C: read a characteristic value with Read Blob requests."""
    offset = 0
    parts: list[bytes] = []
    for _ in range(0x10000):
        raw = await channel.request(att.ATT_Read_Blob_Request(handle, offset))
        error = _parse_error(raw)
        require(error is None, f"Read Blob Request failed: {raw.hex()}")
        _require_response(raw, 0x0D, "Read Blob Response")
        part = raw[1:]
        require(
            len(part) <= channel.mtu - 1,
            f"Read Blob Response has {len(part)} octets, above ATT_MTU-1 {channel.mtu - 1}",
        )
        if not part:
            break
        parts.append(part)
        offset += len(part)
        require(offset <= 0xFFFF, "Read Blob offset moved past 0xffff")
        if len(part) < channel.mtu - 1:
            break
    else:
        raise AssertionError("Read Blob sequence did not terminate")
    return b"".join(parts)


async def write_without_response(
    channel: AttChannel, handle: int, value: bytes
) -> None:
    """GATT/SR/GAW/BV-01-C: send a Write Command."""
    require(
        len(value) <= channel.mtu - 3,
        f"Write Command value is {len(value)} octets, above ATT_MTU-3 {channel.mtu - 3}",
    )
    await channel.command(att.ATT_Write_Command(handle, value))


async def write_characteristic_value(
    channel: AttChannel, handle: int, value: bytes
) -> None:
    """GATT/SR/GAW/BV-03-C: write a characteristic value with Write Request."""
    require(
        len(value) <= channel.mtu - 3,
        f"Write Request value is {len(value)} octets, above ATT_MTU-3 {channel.mtu - 3}",
    )
    raw = await channel.request(att.ATT_Write_Request(handle, value))
    error = _parse_error(raw)
    require(error is None, f"Write Request failed: {raw.hex()}")
    require(raw == b"\x13", f"expected Write Response (0x13), got {raw.hex()}")


async def write_long_characteristic_value(
    channel: AttChannel, handle: int, value: bytes
) -> None:
    """GATT/SR/GAW/BV-05-C: write a long characteristic value with Prepare and Execute."""
    chunk_size = channel.mtu - 5
    require(chunk_size > 0, "ATT MTU is too small for Prepare Write")
    offset = 0
    for _ in range(0x10000):
        if offset >= len(value):
            break
        chunk = value[offset : offset + chunk_size]
        raw = await channel.request(
            att.ATT_Prepare_Write_Request(handle, offset, chunk)
        )
        error = _parse_error(raw)
        require(error is None, f"Prepare Write Request failed: {raw.hex()}")
        _require_response(raw, 0x17, "Prepare Write Response")
        require(
            len(raw) == 5 + len(chunk),
            f"Prepare Write Response has {len(raw)} octets, expected {5 + len(chunk)}",
        )
        response_handle, response_offset = struct.unpack_from("<HH", raw, 1)
        require(
            response_handle == handle,
            f"Prepare Write Response handle is 0x{response_handle:04x}, expected 0x{handle:04x}",
        )
        require(
            response_offset == offset,
            f"Prepare Write Response offset is {response_offset}, expected {offset}",
        )
        require(
            raw[5:] == chunk,
            "Prepare Write Response value does not match the request",
        )
        offset += len(chunk)
    else:
        raise AssertionError("Prepare Write sequence did not terminate")
    raw = await channel.request(att.ATT_Execute_Write_Request(0x01))
    error = _parse_error(raw)
    require(error is None, f"Execute Write Request failed: {raw.hex()}")
    require(raw == b"\x19", f"expected Execute Write Response (0x19), got {raw.hex()}")


def _allows_read(value_length: int | str) -> bool:
    return value_length not in ("skip", "skip-read")


def _allows_write(value_length: int | str) -> bool:
    return value_length not in ("skip", "skip-write")


def _allows_small_read(value_length: int | str) -> bool:
    return value_length == "variable" or isinstance(value_length, int)


def _allows_long_read(value_length: int | str, mtu: int) -> bool:
    return value_length == "variable" or (
        isinstance(value_length, int) and value_length > mtu - 1
    )


def _allows_small_write(value_length: int | str, mtu: int) -> bool:
    return value_length == "variable" or (
        isinstance(value_length, int) and value_length <= mtu - 3
    )


def _allows_long_write(value_length: int | str, mtu: int) -> bool:
    return value_length == "variable" or (
        isinstance(value_length, int) and value_length > mtu - 3
    )


async def find_primary_service_instances(
    channel: AttChannel, service_uuid: UUID
) -> list[tuple[int, int]]:
    """Find primary service handle ranges with 16-bit and 128-bit UUID forms."""
    forms = uuid_forms(service_uuid)
    results = []
    for form in forms:
        results.append(await discover_primary_services_by_uuid(channel, form))
    for other in results[1:]:
        require(
            other == results[0],
            f"service discovery with 16-bit and 128-bit UUID forms differs: {results[0]} vs {other}",
        )
    return results[0]


async def run_service_ggit(
    channel: AttChannel,
    service_uuid: UUID,
    unique: bool = True,
    mandatory_characteristics: tuple[UUID, ...] = (),
) -> ServiceResult:
    """Execute SGGIT/SER (GATT.TS.p26 §6.3.1) for a primary service."""
    discovered = await discover_all_primary_services(channel)
    instances = [service for service in discovered if service.uuid == service_uuid]
    require(
        instances,
        f"service {service_uuid.to_hex_str()} was not returned by primary service discovery",
    )
    if unique:
        require(
            len(instances) == 1,
            f"service {service_uuid.to_hex_str()} has {len(instances)} instances, expected one",
        )
    ranges = await find_primary_service_instances(channel, service_uuid)
    require(
        ranges,
        f"service {service_uuid.to_hex_str()} was not found by service UUID discovery",
    )
    if unique:
        require(
            len(ranges) == 1,
            f"service {service_uuid.to_hex_str()} returned {len(ranges)} handle ranges, expected one",
        )
    expected_ranges = [(service.start_handle, service.end_handle) for service in instances]
    require(
        ranges == expected_ranges,
        f"service discovery by UUID returned {ranges}, expected {expected_ranges}",
    )

    characteristics: list[CharacteristicDeclaration] = []
    for service in instances:
        declarations = await discover_characteristics(
            channel, service.start_handle, service.end_handle
        )
        for mandatory in mandatory_characteristics:
            require(
                any(declaration.uuid == mandatory for declaration in declarations),
                f"mandatory characteristic {mandatory.to_hex_str()} is missing",
            )
        characteristics.extend(declarations)
    return ServiceResult(
        instances=instances,
        discovered_ranges=ranges,
        characteristics=characteristics,
    )


async def _verify_characteristic(
    channel: AttChannel,
    declaration: CharacteristicDeclaration,
    spec: CharacteristicSpec,
) -> CharacteristicResult:
    descriptors = await discover_descriptors(
        channel, declaration.value_handle + 1, declaration.end_handle
    )
    descriptor_uuids = {descriptor.uuid for descriptor in descriptors}
    for expected_descriptor in spec.descriptors:
        require(
            expected_descriptor in descriptor_uuids,
            f"characteristic {spec.uuid.to_hex_str()} is missing descriptor {expected_descriptor.to_hex_str()}",
        )
    if declaration.properties & (PROP_NOTIFY | PROP_INDICATE):
        require(
            CCCD in descriptor_uuids,
            f"characteristic {spec.uuid.to_hex_str()} supports notifications or indications without a CCCD",
        )
    if declaration.properties & PROP_BROADCAST:
        require(
            SCCD in descriptor_uuids,
            f"characteristic {spec.uuid.to_hex_str()} supports broadcast without an SCCD",
        )

    read_descriptors: list[Descriptor] = []
    for descriptor in descriptors:
        if descriptor.uuid in (CCCD, SCCD):
            value = await read_attribute(channel, descriptor.handle)
            read_descriptors.append(
                Descriptor(
                    handle=descriptor.handle,
                    uuid=descriptor.uuid,
                    uuid_bytes=descriptor.uuid_bytes,
                    value=value,
                )
            )
        else:
            read_descriptors.append(descriptor)

    value: bytes | None = None
    short_value: bytes | None = None
    uuid_values: list[bytes] = []
    long_value: bytes | None = None
    read_allowed = _allows_read(spec.value_length) and bool(
        declaration.properties & PROP_READ
    )
    if read_allowed:
        if _allows_small_read(spec.value_length):
            short_value = await read_attribute(channel, declaration.value_handle)
        uuid_widths = uuid_forms(spec.uuid)
        for form in uuid_widths:
            entries = await read_by_type_uuid(
                channel, declaration.declaration_handle, declaration.end_handle, form
            )
            matches = [
                found_value
                for found_handle, found_value in entries
                if found_handle == declaration.value_handle
            ]
            require(
                len(matches) == 1,
                f"Read using Characteristic UUID returned {len(matches)} values for handle 0x{declaration.value_handle:04x}",
            )
            uuid_values.append(matches[0])
        if _allows_long_read(spec.value_length, channel.mtu):
            long_value = await read_long_value(channel, declaration.value_handle)
        value = long_value if long_value is not None else short_value
        require(value is not None, "characteristic value was not read")
        if isinstance(spec.value_length, int):
            require(
                len(value) == spec.value_length,
                f"characteristic {spec.uuid.to_hex_str()} value length is {len(value)}, expected {spec.value_length}",
            )
        if short_value is not None:
            expected_length = min(len(value), channel.mtu - 1)
            require(
                len(short_value) == expected_length,
                f"Read Response returned {len(short_value)} octets, expected {expected_length}",
            )
            require(
                short_value == value[: len(short_value)],
                f"Read Response value {short_value.hex()} does not match characteristic value {value.hex()}",
            )
        if uuid_values:
            max_uuid_value = min(channel.mtu - 4, 253)
            expected_prefix = value[: min(len(value), max_uuid_value)]
            for form, returned in zip(uuid_widths, uuid_values):
                require(
                    returned == expected_prefix,
                    f"Read using {form.to_hex_str()} returned {returned.hex()}, expected {expected_prefix.hex()}",
                )
        for byte_index, mask, name in spec.reserved_bits:
            require(
                0 <= byte_index < len(value),
                f"{name}: value has {len(value)} octets, cannot check byte {byte_index}",
            )
            offending = value[byte_index] & mask
            require(
                offending == 0,
                f"{name}: reserved bits 0x{offending:02x} are set in byte {byte_index}",
            )
        if spec.validate_value is not None:
            spec.validate_value(value)

    write_readback: bytes | None = None
    write_allowed = _allows_write(spec.value_length)
    if write_allowed and declaration.properties & PROP_WRITE_WITHOUT_RESPONSE:
        require(
            spec.write_value is not None,
            f"characteristic {spec.uuid.to_hex_str()} needs a write value",
        )
        await write_without_response(channel, declaration.value_handle, spec.write_value)
        if declaration.properties & PROP_READ:
            write_readback = await read_attribute(channel, declaration.value_handle)
            require(
                write_readback == spec.write_value,
                "Write Command readback does not match the written value",
            )
    if write_allowed and declaration.properties & PROP_WRITE:
        require(
            spec.write_value is not None,
            f"characteristic {spec.uuid.to_hex_str()} needs a write value",
        )
        if _allows_small_write(len(spec.write_value), channel.mtu):
            await write_characteristic_value(
                channel, declaration.value_handle, spec.write_value
            )
            if declaration.properties & PROP_READ:
                write_readback = await read_attribute(channel, declaration.value_handle)
                require(
                    write_readback == spec.write_value,
                    "Write Request readback does not match the written value",
                )
        elif _allows_long_write(len(spec.write_value), channel.mtu):
            await write_long_characteristic_value(
                channel, declaration.value_handle, spec.write_value
            )

    return CharacteristicResult(
        declaration=declaration,
        descriptors=read_descriptors,
        value=value,
        short_value=short_value,
        uuid_values=uuid_values,
        long_value=long_value,
        write_readback=write_readback,
    )


async def run_characteristic_ggit(
    channel: AttChannel,
    service_uuid: UUID,
    spec: CharacteristicSpec,
    service_unique: bool = True,
) -> list[CharacteristicResult]:
    """Execute SGGIT/CHA (GATT.TS.p26 §6.3.2) for a characteristic in a service."""
    service_ranges = await find_primary_service_instances(channel, service_uuid)
    require(
        service_ranges,
        f"service {service_uuid.to_hex_str()} was not found by service UUID discovery",
    )
    if service_unique:
        require(
            len(service_ranges) == 1,
            f"service {service_uuid.to_hex_str()} has {len(service_ranges)} instances, expected one",
        )

    declarations: list[CharacteristicDeclaration] = []
    for start_handle, end_handle in service_ranges:
        declarations.extend(
            await discover_characteristics(channel, start_handle, end_handle)
        )
    matching = [declaration for declaration in declarations if declaration.uuid == spec.uuid]
    require(
        matching,
        f"characteristic {spec.uuid.to_hex_str()} was not found in service {service_uuid.to_hex_str()}",
    )
    if spec.unique:
        require(
            len(matching) == 1,
            f"characteristic {spec.uuid.to_hex_str()} has {len(matching)} instances, expected one",
        )
    for declaration in matching:
        if spec.exact_properties:
            require(
                declaration.properties == spec.properties,
                f"characteristic {spec.uuid.to_hex_str()} has properties 0x{declaration.properties:02x}, expected 0x{spec.properties:02x}",
            )
        else:
            require(
                declaration.properties & spec.properties == spec.properties,
                f"characteristic {spec.uuid.to_hex_str()} has properties 0x{declaration.properties:02x}, missing 0x{spec.properties ^ (declaration.properties & spec.properties):02x}",
            )

    results = []
    for declaration in matching:
        results.append(await _verify_characteristic(channel, declaration, spec))
    return results
