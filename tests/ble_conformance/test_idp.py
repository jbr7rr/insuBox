"""Insulin Delivery Profile sensor advertising tests from IDP.TS.p2."""

from types import SimpleNamespace

import pytest
from bumble.core import AdvertisingData
from bumble.hci import Address

from ble_common.phone import INSULIN_DELIVERY_SERVICE

SERVICE_UUID_AD_TYPES = (
    AdvertisingData.COMPLETE_LIST_OF_16_BIT_SERVICE_CLASS_UUIDS,
    AdvertisingData.INCOMPLETE_LIST_OF_16_BIT_SERVICE_CLASS_UUIDS,
    AdvertisingData.COMPLETE_LIST_OF_128_BIT_SERVICE_CLASS_UUIDS,
    AdvertisingData.INCOMPLETE_LIST_OF_128_BIT_SERVICE_CLASS_UUIDS,
)
DISCOVERABLE_FLAGS = (
    AdvertisingData.LE_GENERAL_DISCOVERABLE_MODE_FLAG,
    AdvertisingData.LE_LIMITED_DISCOVERABLE_MODE_FLAG,
)


def _has_uuid(packet, uuid) -> bool:
    for ad_type in SERVICE_UUID_AD_TYPES:
        values = packet.data.get(ad_type)
        if values and uuid in values:
            return True
    return False


def _has_local_name(packet) -> bool:
    return any(
        bool(packet.data.get(ad_type))
        for ad_type in (
            AdvertisingData.COMPLETE_LOCAL_NAME,
            AdvertisingData.SHORTENED_LOCAL_NAME,
        )
    )


def _has_appearance(packet) -> bool:
    return any(ad_type == AdvertisingData.APPEARANCE for ad_type, _ in packet.data.ad_structures)


def _is_gap_discoverable(packet) -> bool:
    flags = packet.data.get(AdvertisingData.FLAGS)
    return bool(flags is not None and flags & (DISCOVERABLE_FLAGS[0] | DISCOVERABLE_FLAGS[1]))


async def _active_scan(pump, new_phone):
    phone = await new_phone()
    await pump.open_pairing_window()
    return await phone.scan_packets(1.2, active=True)


def _pump_packets(packets, identify):
    identified = [packet for packet in packets if identify(packet)]
    assert identified, "pump packet not observed"
    address = identified[0].address
    pump_packets = [packet for packet in packets if packet.address == address]
    advertising = [packet for packet in pump_packets if not packet.is_scan_response]
    assert advertising, "no advertising packet observed"
    return advertising, [packet for packet in pump_packets if packet.is_scan_response]


def _check_field_in_one_packet(packets, field_check):
    advertising, scan_responses = _pump_packets(packets, lambda packet: _has_uuid(packet, INSULIN_DELIVERY_SERVICE))
    assert scan_responses, "no scan response packet observed"
    assert any(packet.is_connectable for packet in advertising), "pump is not connectable"
    in_advertising = any(field_check(packet) for packet in advertising)
    in_scan_response = any(field_check(packet) for packet in scan_responses)
    assert in_advertising or in_scan_response, "field is in neither packet"
    assert not (in_advertising and in_scan_response), "field is in both packets"


@pytest.mark.asyncio
@pytest.mark.tc("IDP/SEN/IDSA/BV-01-C")
async def test_IDP_SEN_IDSA_BV_01_C(pump, new_phone):
    """IDP.TS.p2 §4.3; IDP 1.0.1 §3.1.2.1. Discoverable advertising includes the IDS UUID."""
    # setup and procedure: active scan so the pump can be identified by its name in either packet
    packets = await _active_scan(pump, new_phone)
    advertising, _ = _pump_packets(packets, _has_local_name)
    # verdict: every advertising packet announces the IDS UUID in a GAP discoverable mode
    assert all(_is_gap_discoverable(packet) for packet in advertising), (
        "pump is not in a GAP discoverable mode"
    )
    assert all(_has_uuid(packet, INSULIN_DELIVERY_SERVICE) for packet in advertising), (
        "IDS UUID is missing from an advertising packet"
    )


@pytest.mark.asyncio
@pytest.mark.tc("IDP/SEN/IDSA/BV-02-C")
async def test_IDP_SEN_IDSA_BV_02_C(pump, new_phone):
    """IDP.TS.p2 §4.3; IDP 1.0.1 §3.1.2.2. Connectable advertising puts the local name in one packet only."""
    # setup and procedure: active scan while connectable
    packets = await _active_scan(pump, new_phone)
    _check_field_in_one_packet(packets, _has_local_name)


@pytest.mark.asyncio
@pytest.mark.tc("IDP/SEN/IDSA/BV-03-C")
async def test_IDP_SEN_IDSA_BV_03_C(pump, new_phone):
    """IDP.TS.p2 §4.3; IDP 1.0.1 §3.1.2.3. Connectable advertising puts appearance in one packet only."""
    # setup and procedure: active scan while connectable
    packets = await _active_scan(pump, new_phone)
    _check_field_in_one_packet(packets, _has_appearance)


def _packet(address, structures, *, scan_response=False, connectable=True):
    return SimpleNamespace(
        address=address,
        data=AdvertisingData(structures),
        is_scan_response=scan_response,
        is_connectable=connectable,
    )


def test_ids_uuid_with_name_only_in_scan_response():
    address = Address("C0:00:00:00:00:01")
    advertising = _packet(
        address,
        [
            (AdvertisingData.FLAGS, bytes([0x06])),
            (
                AdvertisingData.COMPLETE_LIST_OF_16_BIT_SERVICE_CLASS_UUIDS,
                INSULIN_DELIVERY_SERVICE.to_pdu_bytes(),
            ),
        ],
    )
    scan_response = _packet(
        address,
        [(AdvertisingData.COMPLETE_LOCAL_NAME, b"InsuBox")],
        scan_response=True,
    )
    advertising_packets, _ = _pump_packets([advertising, scan_response], _has_local_name)
    assert advertising_packets == [advertising]
    assert all(_is_gap_discoverable(packet) for packet in advertising_packets)
    assert all(_has_uuid(packet, INSULIN_DELIVERY_SERVICE) for packet in advertising_packets)
    _check_field_in_one_packet([advertising, scan_response], _has_local_name)


def test_field_in_both_packets_is_rejected():
    address = Address("C0:00:00:00:00:01")
    advertising = _packet(
        address,
        [
            (AdvertisingData.FLAGS, bytes([0x06])),
            (
                AdvertisingData.COMPLETE_LIST_OF_16_BIT_SERVICE_CLASS_UUIDS,
                INSULIN_DELIVERY_SERVICE.to_pdu_bytes(),
            ),
            (AdvertisingData.COMPLETE_LOCAL_NAME, b"InsuBox"),
        ],
    )
    scan_response = _packet(
        address,
        [(AdvertisingData.COMPLETE_LOCAL_NAME, b"InsuBox")],
        scan_response=True,
    )
    with pytest.raises(AssertionError, match="both packets"):
        _check_field_in_one_packet([advertising, scan_response], _has_local_name)


def test_missing_scan_response_is_rejected():
    address = Address("C0:00:00:00:00:01")
    advertising = _packet(
        address,
        [
            (AdvertisingData.FLAGS, bytes([0x06])),
            (
                AdvertisingData.COMPLETE_LIST_OF_16_BIT_SERVICE_CLASS_UUIDS,
                INSULIN_DELIVERY_SERVICE.to_pdu_bytes(),
            ),
            (AdvertisingData.COMPLETE_LOCAL_NAME, b"InsuBox"),
        ],
    )
    with pytest.raises(AssertionError, match="no scan response"):
        _check_field_in_one_packet([advertising], _has_local_name)
