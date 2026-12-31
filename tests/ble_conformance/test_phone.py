"""Focused tests for simulated phone controller scan response handling."""

import asyncio

import pytest
from bumble import hci, ll
from bumble.controller import Controller
from bumble.hci import Address
from bumble.link import LocalLink

from ble_common.phone import ScanningController

pytestmark = pytest.mark.asyncio

ADVERTISER = Address("C0:00:00:00:00:99")


class RecordingHost:
    def __init__(self):
        self.packets: list[bytes] = []

    def on_packet(self, packet: bytes) -> None:
        self.packets.append(packet)


def _start_active_scan(controller):
    controller.on_hci_le_set_extended_scan_parameters_command(
        hci.HCI_LE_Set_Extended_Scan_Parameters_Command(
            own_address_type=0,
            scanning_filter_policy=0,
            scanning_phys=1,
            scan_types=[hci.HCI_LE_Set_Extended_Scan_Parameters_Command.ACTIVE_SCANNING],
            scan_intervals=[10],
            scan_windows=[10],
        )
    )
    controller.le_scan_enable = True


async def _advertising_reports(controller, host):
    controller.on_advertising_pdu(ll.AdvInd(advertiser_address=ADVERTISER, data=b"\x02\x01\x06"))
    await asyncio.sleep(0)
    reports = []
    for raw in host.packets:
        packet = hci.HCI_Packet.from_bytes(raw)
        if isinstance(packet, hci.HCI_LE_Extended_Advertising_Report_Event):
            reports.extend(packet.reports)
    return reports


async def test_active_scan_without_advertiser_sends_no_scan_response():
    link = LocalLink()
    controller = ScanningController("phone", link=link)
    host = RecordingHost()
    controller.host = host
    _start_active_scan(controller)
    reports = await _advertising_reports(controller, host)
    event_types = hci.HCI_LE_Extended_Advertising_Report_Event.EventType
    assert [report.event_type for report in reports] == [event_types.CONNECTABLE_ADVERTISING]


async def test_zero_length_scan_response_is_not_treated_as_absent():
    link = LocalLink()
    advertiser = Controller("pump", link=link, public_address=ADVERTISER)
    advertiser.le_legacy_advertiser.enabled = True
    advertiser.le_legacy_advertiser.scan_response_data = b""
    controller = ScanningController("phone", link=link)
    host = RecordingHost()
    controller.host = host
    _start_active_scan(controller)
    reports = await _advertising_reports(controller, host)
    event_types = hci.HCI_LE_Extended_Advertising_Report_Event.EventType
    assert [report.event_type for report in reports] == [
        event_types.CONNECTABLE_ADVERTISING,
        event_types.SCAN_RESPONSE,
    ]
    assert reports[1].data == b""
