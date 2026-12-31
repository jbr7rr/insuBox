"""Insulin Delivery Profile sensor advertising tests from IDP.TS.p2."""

import pytest
from bumble.core import AdvertisingData

from ble_common.phone import INSULIN_DELIVERY_SERVICE

pytestmark = pytest.mark.asyncio

SERVICE_UUID_AD_TYPES = (
    AdvertisingData.COMPLETE_LIST_OF_16_BIT_SERVICE_CLASS_UUIDS,
    AdvertisingData.INCOMPLETE_LIST_OF_16_BIT_SERVICE_CLASS_UUIDS,
    AdvertisingData.COMPLETE_LIST_OF_128_BIT_SERVICE_CLASS_UUIDS,
    AdvertisingData.INCOMPLETE_LIST_OF_128_BIT_SERVICE_CLASS_UUIDS,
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
    return any(
        ad_type == AdvertisingData.APPEARANCE
        for ad_type, _ in packet.data.ad_structures
    )


async def _active_scan(pump, new_phone):
    phone = await new_phone()
    await pump.open_pairing_window()
    return await phone.scan_packets(1.2, active=True)


def _pump_packets(packets, field_check):
    identified = [packet for packet in packets if _has_uuid(packet, INSULIN_DELIVERY_SERVICE)]
    assert identified, "pump packet with IDS UUID not observed"
    address = identified[0].address
    pump_packets = [packet for packet in packets if packet.address == address]
    advertising = [packet for packet in pump_packets if not packet.is_scan_response]
    scan_responses = [packet for packet in pump_packets if packet.is_scan_response]
    assert advertising, "no advertising packet observed"
    assert scan_responses, "no scan response packet observed"
    assert any(packet.is_connectable for packet in advertising), "pump is not connectable"
    in_advertising = any(field_check(packet) for packet in advertising)
    in_scan_response = any(field_check(packet) for packet in scan_responses)
    return in_advertising, in_scan_response


@pytest.mark.tc("IDP/SEN/IDSA/BV-01-C")
async def test_IDP_SEN_IDSA_BV_01_C(pump, new_phone):
    """IDP.TS.p2 §4.3; IDP 1.0.1 §3.1.2.1. Discoverable advertising includes the IDS UUID."""
    # setup: discoverable advertising
    phone = await new_phone()
    await pump.open_pairing_window()
    packets = await phone.scan_packets(1.2, active=False)
    pump_packets = [
        packet
        for packet in packets
        if not packet.is_scan_response
        and packet.data.get(AdvertisingData.COMPLETE_LOCAL_NAME) == "InsuBox"
    ]
    assert pump_packets, "pump advertising packet not observed"
    advertising = max(pump_packets, key=lambda packet: packet.is_connectable)
    # procedure
    flags = advertising.data.get(AdvertisingData.FLAGS)
    # verdict
    assert advertising.is_connectable
    assert flags is not None and flags & AdvertisingData.LE_GENERAL_DISCOVERABLE_MODE_FLAG
    assert _has_uuid(advertising, INSULIN_DELIVERY_SERVICE)


@pytest.mark.tc("IDP/SEN/IDSA/BV-02-C")
async def test_IDP_SEN_IDSA_BV_02_C(pump, new_phone):
    """IDP.TS.p2 §4.3; IDP 1.0.1 §3.1.2.2. Connectable advertising puts the local name in one packet only."""
    # setup and procedure: active scan while connectable
    packets = await _active_scan(pump, new_phone)
    in_advertising, in_scan_response = _pump_packets(packets, _has_local_name)
    # verdict
    assert in_advertising or in_scan_response, "local name is in neither packet"
    assert not (in_advertising and in_scan_response), "local name is in both packets"


@pytest.mark.tc("IDP/SEN/IDSA/BV-03-C")
async def test_IDP_SEN_IDSA_BV_03_C(pump, new_phone):
    """IDP.TS.p2 §4.3; IDP 1.0.1 §3.1.2.3. Connectable advertising puts appearance in one packet only."""
    # setup and procedure: active scan while connectable
    packets = await _active_scan(pump, new_phone)
    in_advertising, in_scan_response = _pump_packets(packets, _has_appearance)
    # verdict
    assert in_advertising or in_scan_response, "appearance is in neither packet"
    assert not (in_advertising and in_scan_response), "appearance is in both packets"
