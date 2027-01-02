"""Insulin Delivery Service discovery, configuration and read conformance tests from IDS.TS.p1."""

import asyncio

import pytest

from ble_common.ggit import (
    CCCD,
    PROP_INDICATE,
    PROP_NOTIFY,
    PROP_READ,
    PROP_WRITE,
    AttChannel,
    CharacteristicSpec,
    configure_cccd,
    find_single_characteristic,
    read_attribute,
    run_characteristic_ggit,
    run_service_ggit,
    write_characteristic_value,
)
from ble_common.phone import (
    IDD_ANNUNCIATION,
    IDD_COMMAND,
    IDD_COMMAND_DATA,
    IDD_FEATURES,
    IDD_HISTORY_DATA,
    IDD_RECORD_ACCESS,
    IDD_STATUS,
    IDD_STATUS_CHANGED,
    IDD_STATUS_READER,
    INSULIN_DELIVERY_SERVICE,
)
from ble_common.steps import paired_phone, reconnect, sfloat

pytestmark = pytest.mark.asyncio

THERAPY_CONTROL_STATES = {0x0F, 0x33, 0x3C, 0x55}
OPERATIONAL_STATES = {0x0F, 0x33, 0x3C, 0x55, 0x5A, 0x66, 0x96}
ANNUNCIATION_STATUSES = {0x0F, 0x33, 0x3C, 0x55}
SFLOAT_NAN = 0x07FF
# Declared IDS feature set: Basal Rate, TBR Absolute, Fast Bolus and Bolus Activation Type.
EXPECTED_FEATURE_FLAGS = 0x000426


async def _check_characteristic(pump, new_phone, uuid, properties):
    phone = await paired_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    spec = CharacteristicSpec(
        uuid=uuid,
        properties=properties,
        skip_read=True,
    )
    # procedure: GATT.TS.p26 §6.3.2 SGGIT/CHA; IDS.TS.p1 Table 4.3 specifies Skip value length
    results = await run_characteristic_ggit(channel, INSULIN_DELIVERY_SERVICE, spec)
    # verdict
    assert len(results) == 1
    if properties & (PROP_NOTIFY | PROP_INDICATE):
        descriptors = [descriptor for descriptor in results[0].descriptors if descriptor.uuid == CCCD]
        assert len(descriptors) == 1
        assert descriptors[0].value is not None and len(descriptors[0].value) == 2
    return results[0]


async def _check_configure(pump, new_phone, uuid, value):
    phone = await paired_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    located = await find_single_characteristic(channel, INSULIN_DELIVERY_SERVICE, uuid)
    # procedure: disable, read, write the test value, read again
    disabled, enabled = await configure_cccd(channel, located, value)
    # verdict
    assert disabled == b"\x00\x00", f"disabled CCCD read 0x{disabled.hex()}, expected 0x0000"
    assert enabled == value, f"configured CCCD read 0x{enabled.hex()}, expected 0x{value.hex()}"


@pytest.mark.tc("IDS/SEN/SGGIT/SER/BV-01-C")
async def test_IDS_SEN_SGGIT_SER_BV_01_C(pump, new_phone):
    """IDS.TS.p1 §4.3 Table 4.3; IDS 1.0.1 §2. IDS is a primary service with all mandatory characteristics."""
    # setup
    phone = await paired_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    # procedure: GATT.TS.p26 §6.3.1 SGGIT/SER
    result = await run_service_ggit(
        channel,
        INSULIN_DELIVERY_SERVICE,
        unique=True,
        mandatory_characteristics=(
            IDD_STATUS_CHANGED,
            IDD_STATUS,
            IDD_ANNUNCIATION,
            IDD_FEATURES,
            IDD_STATUS_READER,
        ),
    )
    # verdict
    assert result.instances
    assert result.discovered_ranges == [
        (instance.start_handle, instance.end_handle) for instance in result.instances
    ]


@pytest.mark.tc("IDS/SEN/SGGIT/CHA/BV-02-C")
async def test_IDS_SEN_SGGIT_CHA_BV_02_C(pump, new_phone):
    """IDS.TS.p1 §4.3 Table 4.3; IDS 1.0.1 §3.2. IDD Status Changed has Read and Indicate properties."""
    await _check_characteristic(pump, new_phone, IDD_STATUS_CHANGED, PROP_READ | PROP_INDICATE)


@pytest.mark.tc("IDS/SEN/SGGIT/CHA/BV-03-C")
async def test_IDS_SEN_SGGIT_CHA_BV_03_C(pump, new_phone):
    """IDS.TS.p1 §4.3 Table 4.3; IDS 1.0.1 §3.3. IDD Status has Read and Indicate properties."""
    await _check_characteristic(pump, new_phone, IDD_STATUS, PROP_READ | PROP_INDICATE)


@pytest.mark.tc("IDS/SEN/SGGIT/CHA/BV-04-C")
async def test_IDS_SEN_SGGIT_CHA_BV_04_C(pump, new_phone):
    """IDS.TS.p1 §4.3 Table 4.3; IDS 1.0.1 §3.4. IDD Annunciation Status has Read and Indicate properties."""
    await _check_characteristic(pump, new_phone, IDD_ANNUNCIATION, PROP_READ | PROP_INDICATE)


@pytest.mark.tc("IDS/SEN/SGGIT/CHA/BV-05-C")
async def test_IDS_SEN_SGGIT_CHA_BV_05_C(pump, new_phone):
    """IDS.TS.p1 §4.3 Table 4.3; IDS 1.0.1 §3.5. IDD Features has Read and Indicate properties."""
    await _check_characteristic(pump, new_phone, IDD_FEATURES, PROP_READ | PROP_INDICATE)


@pytest.mark.tc("IDS/SEN/SGGIT/CHA/BV-06-C")
async def test_IDS_SEN_SGGIT_CHA_BV_06_C(pump, new_phone):
    """IDS.TS.p1 §4.3 Table 4.3; IDS 1.0.1 §3.6. IDD Status Reader CP has Write and Indicate properties."""
    await _check_characteristic(pump, new_phone, IDD_STATUS_READER, PROP_WRITE | PROP_INDICATE)


@pytest.mark.tc("IDS/SEN/SGGIT/CHA/BV-07-C")
async def test_IDS_SEN_SGGIT_CHA_BV_07_C(pump, new_phone):
    """IDS.TS.p1 §4.3 Table 4.3; IDS 1.0.1 §3.7. IDD Command CP has Write and Indicate properties."""
    await _check_characteristic(pump, new_phone, IDD_COMMAND, PROP_WRITE | PROP_INDICATE)


@pytest.mark.tc("IDS/SEN/SGGIT/CHA/BV-08-C")
async def test_IDS_SEN_SGGIT_CHA_BV_08_C(pump, new_phone):
    """IDS.TS.p1 §4.3 Table 4.3; IDS 1.0.1 §3.8. IDD Command Data has the Notify property."""
    await _check_characteristic(pump, new_phone, IDD_COMMAND_DATA, PROP_NOTIFY)


@pytest.mark.tc("IDS/SEN/SGGIT/CHA/BV-09-C")
async def test_IDS_SEN_SGGIT_CHA_BV_09_C(pump, new_phone):
    """IDS.TS.p1 §4.3 Table 4.3; IDS 1.0.1 §3.9. IDD RACP has Write and Indicate properties."""
    await _check_characteristic(pump, new_phone, IDD_RECORD_ACCESS, PROP_WRITE | PROP_INDICATE)


@pytest.mark.tc("IDS/SEN/SGGIT/CHA/BV-10-C")
async def test_IDS_SEN_SGGIT_CHA_BV_10_C(pump, new_phone):
    """IDS.TS.p1 §4.3 Table 4.3; IDS 1.0.1 §3.10. IDD History Data has the Notify property."""
    await _check_characteristic(pump, new_phone, IDD_HISTORY_DATA, PROP_NOTIFY)


@pytest.mark.tc("IDS/SEN/SGGIT/CHA/BV-11-C")
async def test_IDS_SEN_SGGIT_CHA_BV_11_C(pump, new_phone):
    """IDS.TS.p1 §4.3 Table 4.3; IDS 1.0.1 §3.5.1. IDD Features has Read and Indicate when features can change."""
    # setup
    phone = await paired_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    located = await find_single_characteristic(channel, INSULIN_DELIVERY_SERVICE, IDD_FEATURES)
    # procedure: GATT.TS.p26 §6.3.2 SGGIT/CHA requires every listed property
    properties = located.declaration.properties
    assert properties == PROP_READ | PROP_INDICATE, (
        f"IDD Features properties 0x{properties:02x}, expected 0x22 (Read, Indicate)"
    )
    spec = CharacteristicSpec(uuid=IDD_FEATURES, properties=PROP_READ | PROP_INDICATE, skip_read=True)
    results = await run_characteristic_ggit(channel, INSULIN_DELIVERY_SERVICE, spec)
    # verdict
    assert len(results) == 1
    descriptors = [descriptor for descriptor in results[0].descriptors if descriptor.uuid == CCCD]
    assert len(descriptors) == 1
    assert descriptors[0].value is not None and len(descriptors[0].value) == 2


@pytest.mark.tc("IDS/SEN/SGGIT/ISFC/BV-12-C")
async def test_IDS_SEN_SGGIT_ISFC_BV_12_C(pump, new_phone):
    """IDS.TS.p1 §4.3.1 Table 4.4; GATT.TS.p26 §6.3.9. A changed Features value is indicated after reconnect."""
    # setup: bonded connection and GATT/SR/GAD/BV-05-C + BV-06-C discovery of IDD Features and its CCCD
    phone = await paired_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    located = await find_single_characteristic(channel, INSULIN_DELIVERY_SERVICE, IDD_FEATURES)
    assert located.declaration.properties & PROP_INDICATE, "IDD Features lacks Indicate property"
    cccds = [descriptor for descriptor in located.descriptors if descriptor.uuid == CCCD]
    assert len(cccds) == 1, f"expected one IDD Features CCCD, found {len(cccds)}"
    value_handle = located.declaration.value_handle
    original = await read_attribute(channel, value_handle)
    assert len(original) == 8, f"IDD Features is {len(original)} octets, expected 8"
    changed_flags = EXPECTED_FEATURE_FLAGS | 0x000008  # TBR Relative bit
    expected = original[:5] + changed_flags.to_bytes(3, "little")

    try:
        # procedure: enable indications, disconnect, change Features via Upper Tester, reconnect
        await write_characteristic_value(channel, cccds[0].handle, b"\x02\x00")
        await phone.disconnect()
        await pump.command(
            f"ib dispatch SetIddFeaturesOverride {changed_flags}",
            r"Dispatched SetIddFeaturesOverride",
        )
        channels: list[AttChannel] = []
        phone.device.on("connection", lambda connection: channels.append(AttChannel(connection)))
        await reconnect(phone)
        # verdict: the IUT indicates the updated IDD Features value after reconnect
        while True:
            handle, value = await channels[-1].next_indication(5)
            if handle == value_handle:
                break
        assert value == expected, f"indicated IDD Features 0x{value.hex()}, expected 0x{expected.hex()}"
        # Complete an ATT round-trip so the confirmation reaches the pump, then verify no repeat on reconnect
        assert await read_attribute(channels[-1], value_handle) == expected
        await phone.disconnect()
        await reconnect(phone)
        with pytest.raises(asyncio.TimeoutError):
            while True:
                handle, _ = await channels[-1].next_indication(1)
                if handle == value_handle:
                    pytest.fail("IDD Features was indicated again after confirmation")
    finally:
        await pump.command(
            f"ib dispatch SetIddFeaturesOverride {EXPECTED_FEATURE_FLAGS}",
            r"Dispatched SetIddFeaturesOverride",
        )


@pytest.mark.tc("IDS/SEN/CON/BV-01-C")
async def test_IDS_SEN_CON_BV_01_C(pump, new_phone):
    """IDS.TS.p1 §4.4 Table 4.5; IDS 1.0.1 §3.2. IDD Status Changed indication can be disabled and enabled."""
    await _check_configure(pump, new_phone, IDD_STATUS_CHANGED, b"\x02\x00")


@pytest.mark.tc("IDS/SEN/CON/BV-02-C")
async def test_IDS_SEN_CON_BV_02_C(pump, new_phone):
    """IDS.TS.p1 §4.4 Table 4.5; IDS 1.0.1 §3.3. IDD Status indication can be disabled and enabled."""
    await _check_configure(pump, new_phone, IDD_STATUS, b"\x02\x00")


@pytest.mark.tc("IDS/SEN/CON/BV-03-C")
async def test_IDS_SEN_CON_BV_03_C(pump, new_phone):
    """IDS.TS.p1 §4.4 Table 4.5; IDS 1.0.1 §3.4. IDD Annunciation Status indication can be disabled and enabled."""
    await _check_configure(pump, new_phone, IDD_ANNUNCIATION, b"\x02\x00")


@pytest.mark.tc("IDS/SEN/CON/BV-04-C")
async def test_IDS_SEN_CON_BV_04_C(pump, new_phone):
    """IDS.TS.p1 §4.4 Table 4.5; IDS 1.0.1 §3.6. IDD Status Reader CP indication can be disabled and enabled."""
    await _check_configure(pump, new_phone, IDD_STATUS_READER, b"\x02\x00")


@pytest.mark.tc("IDS/SEN/CON/BV-05-C")
async def test_IDS_SEN_CON_BV_05_C(pump, new_phone):
    """IDS.TS.p1 §4.4 Table 4.5; IDS 1.0.1 §3.7. IDD Command CP indication can be disabled and enabled."""
    await _check_configure(pump, new_phone, IDD_COMMAND, b"\x02\x00")


@pytest.mark.tc("IDS/SEN/CON/BV-06-C")
async def test_IDS_SEN_CON_BV_06_C(pump, new_phone):
    """IDS.TS.p1 §4.4 Table 4.5; IDS 1.0.1 §3.8. IDD Command Data notification can be disabled and enabled."""
    await _check_configure(pump, new_phone, IDD_COMMAND_DATA, b"\x01\x00")


@pytest.mark.tc("IDS/SEN/CON/BV-07-C")
async def test_IDS_SEN_CON_BV_07_C(pump, new_phone):
    """IDS.TS.p1 §4.4 Table 4.5; IDS 1.0.1 §3.9. IDD RACP indication can be disabled and enabled."""
    await _check_configure(pump, new_phone, IDD_RECORD_ACCESS, b"\x02\x00")


@pytest.mark.tc("IDS/SEN/CON/BV-08-C")
async def test_IDS_SEN_CON_BV_08_C(pump, new_phone):
    """IDS.TS.p1 §4.4 Table 4.5; IDS 1.0.1 §3.10. IDD History Data notification can be disabled and enabled."""
    await _check_configure(pump, new_phone, IDD_HISTORY_DATA, b"\x01\x00")


@pytest.mark.tc("IDS/SEN/CR/BV-01-C")
async def test_IDS_SEN_CR_BV_01_C(pump, new_phone):
    """IDS.TS.p1 §4.5.1 Table 4.6; IDS 1.0.1 §3.2. IDD Status Changed is a two-octet Flags value."""
    # setup
    phone = await paired_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    located = await find_single_characteristic(channel, INSULIN_DELIVERY_SERVICE, IDD_STATUS_CHANGED)
    # procedure
    value = await read_attribute(channel, located.declaration.value_handle)
    # verdict
    assert len(value) == 2, f"IDD Status Changed is {len(value)} octets, expected 2 without E2E-Protection"
    flags = int.from_bytes(value, "little")
    assert flags & ~0x00FF == 0, f"IDD Status Changed Flags 0x{flags:04x} has RFU bits set"


@pytest.mark.tc("IDS/SEN/CR/BV-02-C")
async def test_IDS_SEN_CR_BV_02_C(pump, new_phone):
    """IDS.TS.p1 §4.5.1 Table 4.6; IDS 1.0.1 §3.3. IDD Status contains valid state, reservoir and flags fields."""
    # setup
    phone = await paired_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    located = await find_single_characteristic(channel, INSULIN_DELIVERY_SERVICE, IDD_STATUS)
    # procedure
    value = await read_attribute(channel, located.declaration.value_handle)
    # verdict
    assert len(value) == 5, f"IDD Status is {len(value)} octets, expected 5 without E2E-Protection"
    assert value[0] in THERAPY_CONTROL_STATES, f"IDD Status therapy state 0x{value[0]:02x} is invalid"
    assert value[1] in OPERATIONAL_STATES, f"IDD Status operational state 0x{value[1]:02x} is invalid"
    if int.from_bytes(value[2:4], "little") != SFLOAT_NAN:
        assert sfloat(value[2:4]) >= 0, "IDD Status reservoir amount is negative"
    assert value[4] & ~0x01 == 0, f"IDD Status Flags 0x{value[4]:02x} has RFU bits set"


@pytest.mark.tc("IDS/SEN/CR/BV-03-C")
async def test_IDS_SEN_CR_BV_03_C(pump, new_phone):
    """IDS.TS.p1 §4.5.1 Table 4.6; IDS 1.0.1 §3.4. IDD Annunciation Status has a consistent record structure."""
    # setup
    phone = await paired_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    located = await find_single_characteristic(channel, INSULIN_DELIVERY_SERVICE, IDD_ANNUNCIATION)
    # procedure
    value = await read_attribute(channel, located.declaration.value_handle)
    # verdict
    assert 1 <= len(value) <= 19, f"IDD Annunciation Status is {len(value)} octets, expected 1..19"
    flags = value[0]
    assert flags & ~0x3F == 0, f"IDD Annunciation Status Flags 0x{flags:02x} has RFU bits set"
    expected_length = 1 + (5 if flags & 0x01 else 0) + 2 * bin(flags & 0x3E).count("1")
    assert len(value) == expected_length, (
        f"IDD Annunciation Status is {len(value)} octets, expected {expected_length} for Flags 0x{flags:02x}"
    )
    if flags & 0x01:
        assert value[5] in ANNUNCIATION_STATUSES, f"IDD Annunciation Status 0x{value[5]:02x} is invalid"


@pytest.mark.tc("IDS/SEN/CR/BV-04-C")
async def test_IDS_SEN_CR_BV_04_C(pump, new_phone):
    """IDS.TS.p1 §4.5.1 Table 4.6; IDS 1.0.1 §3.5. IDD Features has valid E2E, concentration and flags fields."""
    # setup
    phone = await paired_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    located = await find_single_characteristic(channel, INSULIN_DELIVERY_SERVICE, IDD_FEATURES)
    # procedure
    value = await read_attribute(channel, located.declaration.value_handle)
    # verdict
    assert len(value) == 8, f"IDD Features is {len(value)} octets, expected 8"
    crc = int.from_bytes(value[0:2], "little")
    counter = value[2]
    concentration = sfloat(value[3:5])
    flags = int.from_bytes(value[5:8], "little")
    assert concentration > 0, f"IDD Features insulin concentration {concentration} is invalid"
    assert flags & 0x01 == 0, "IDD Features E2E-Protection Supported bit is set, but ICS IDS 3/1 is false"
    assert flags == EXPECTED_FEATURE_FLAGS, (
        f"IDD Features Flags 0x{flags:06x}, expected 0x{EXPECTED_FEATURE_FLAGS:06x} from declared capabilities"
    )
    assert crc == 0xFFFF and counter == 0, (
        f"IDD Features without E2E-Protection has CRC 0x{crc:04x} and counter {counter}, expected 0xFFFF and 0"
    )
