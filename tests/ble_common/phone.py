"""A test phone built on Bumble, on a simulated controller or a real HCI adapter."""

import asyncio
import secrets

from bumble import hci, ll
from bumble.controller import Controller
from bumble.core import AdvertisingData, UUID
from bumble.device import Advertisement, Device, DeviceConfiguration, Peer
from bumble.hci import Address, HCI_ErrorCode, OwnAddressType
from bumble.host import Host
from bumble.keys import MemoryKeyStore
from bumble.pairing import PairingConfig, PairingDelegate
from bumble.transport import open_transport

IDD_STATUS_CHANGED = UUID.from_16_bits(0x2B20)
IDD_STATUS = UUID.from_16_bits(0x2B21)
IDD_ANNUNCIATION = UUID.from_16_bits(0x2B22)
IDD_FEATURES = UUID.from_16_bits(0x2B23)
IDD_STATUS_READER = UUID.from_16_bits(0x2B24)
IDD_COMMAND = UUID.from_16_bits(0x2B25)
IDD_COMMAND_DATA = UUID.from_16_bits(0x2B26)
IDD_RECORD_ACCESS = UUID.from_16_bits(0x2B27)
IDD_HISTORY_DATA = UUID.from_16_bits(0x2B28)
BATTERY_LEVEL = UUID.from_16_bits(0x2A19)
BATTERY_SERVICE = UUID.from_16_bits(0x180F)
DEVICE_INFORMATION = UUID.from_16_bits(0x180A)
INSULIN_DELIVERY_SERVICE = UUID.from_16_bits(0x183A)
SERIAL_NUMBER = UUID.from_16_bits(0x2A25)
FIRMWARE_REVISION = UUID.from_16_bits(0x2A26)
MANUFACTURER_NAME = UUID.from_16_bits(0x2A29)
MODEL_NUMBER = UUID.from_16_bits(0x2A24)
SYSTEM_ID = UUID.from_16_bits(0x2A23)
CURRENT_TIME = UUID.from_16_bits(0x2A2B)
LOCAL_TIME = UUID.from_16_bits(0x2A0F)

LINK_ESTABLISHMENT_SEC = 0.5


class ScanningController(Controller):
    """Simulated controller that reports advertising and scan response packets separately."""

    def on_hci_le_set_extended_scan_parameters_command(self, command):
        result = super().on_hci_le_set_extended_scan_parameters_command(command)
        active = hci.HCI_LE_Set_Extended_Scan_Parameters_Command.ACTIVE_SCANNING
        self._extended_scan_active = active in command.scan_types
        return result

    def _is_active_scan(self) -> bool:
        return getattr(self, "_extended_scan_active", False) or (
            self.le_scan_type == hci.HCI_LE_Set_Scan_Parameters_Command.ACTIVE_SCANNING
        )

    def _scan_response_data(self, address: Address) -> bytes:
        if self.link is None:
            return b""
        advertiser = self.link.find_le_controller(address)
        if advertiser is None:
            return b""
        legacy = getattr(advertiser, "le_legacy_advertiser", None)
        if legacy is None:
            return b""
        return bytes(legacy.scan_response_data)

    def on_advertising_pdu(self, pdu):
        if not isinstance(pdu, ll.AdvInd) or not self.le_scan_enable:
            super().on_advertising_pdu(pdu)
            return

        scan_response_data = self._scan_response_data(pdu.advertiser_address)
        if self.le_features & hci.LeFeatureMask.LE_EXTENDED_ADVERTISING:
            types = hci.HCI_LE_Extended_Advertising_Report_Event.EventType
            self.send_hci_packet(
                hci.HCI_LE_Extended_Advertising_Report_Event(
                    [
                        hci.HCI_LE_Extended_Advertising_Report_Event.Report(
                            event_type=types.CONNECTABLE_ADVERTISING,
                            address_type=pdu.advertiser_address.address_type,
                            address=pdu.advertiser_address,
                            primary_phy=hci.Phy.LE_1M,
                            secondary_phy=hci.Phy.LE_1M,
                            advertising_sid=0,
                            tx_power=0,
                            rssi=-50,
                            periodic_advertising_interval=0,
                            direct_address_type=0,
                            direct_address=hci.Address.ANY,
                            data=pdu.data,
                        )
                    ]
                )
            )
            if self._is_active_scan():
                self.send_hci_packet(
                    hci.HCI_LE_Extended_Advertising_Report_Event(
                        [
                            hci.HCI_LE_Extended_Advertising_Report_Event.Report(
                                event_type=types.SCAN_RESPONSE,
                                address_type=pdu.advertiser_address.address_type,
                                address=pdu.advertiser_address,
                                primary_phy=hci.Phy.LE_1M,
                                secondary_phy=hci.Phy.LE_1M,
                                advertising_sid=0,
                                tx_power=0,
                                rssi=-50,
                                periodic_advertising_interval=0,
                                direct_address_type=0,
                                direct_address=hci.Address.ANY,
                                data=scan_response_data,
                            )
                        ]
                    )
                )
        else:
            types = hci.HCI_LE_Advertising_Report_Event.EventType
            self.send_hci_packet(
                hci.HCI_LE_Advertising_Report_Event(
                    [
                        hci.HCI_LE_Advertising_Report_Event.Report(
                            event_type=types.ADV_IND,
                            address_type=pdu.advertiser_address.address_type,
                            address=pdu.advertiser_address,
                            data=pdu.data,
                            rssi=-50,
                        )
                    ]
                )
            )
            if self._is_active_scan():
                self.send_hci_packet(
                    hci.HCI_LE_Advertising_Report_Event(
                        [
                            hci.HCI_LE_Advertising_Report_Event.Report(
                                event_type=types.SCAN_RSP,
                                address_type=pdu.advertiser_address.address_type,
                                address=pdu.advertiser_address,
                                data=scan_response_data,
                                rssi=-50,
                            )
                        ]
                    )
                )

        pending = self.pending_le_connection
        if pending and pending.peer_address == pdu.advertiser_address:
            self.create_le_connection(pdu.advertiser_address)


class VirtualAdapter:
    """Simulated controllers on the same link as the pump. Any number of phones can be on at once."""

    def __init__(self, link):
        self._link = link

    async def open(self):
        controller = ScanningController("phone", link=self._link)
        return Host(controller, controller), lambda: self._link.remove_controller(controller)

    async def close(self):
        pass


class HciAdapters:
    """Real controllers, e.g. nRF DKs running Zephyr's hci_uart sample. One phone at a time on each."""

    def __init__(self, transport_names):
        self._free = list(transport_names)
        self._transports = {}

    async def open(self):
        if not self._free:
            raise RuntimeError("no free Bluetooth adapter: turn a phone off first")
        name = self._free.pop(0)
        if name not in self._transports:
            self._transports[name] = await open_transport(name)
        transport = self._transports[name]
        return Host(transport.source, transport.sink), lambda: self._free.insert(0, name)

    async def close(self):
        for transport in self._transports.values():
            await transport.close()


class _Prompt(PairingDelegate):
    def __init__(self, accept):
        super().__init__(PairingDelegate.IoCapability.DISPLAY_OUTPUT_AND_YES_NO_INPUT)
        self._accept = accept
        self.passkey = None

    async def compare_numbers(self, number, digits):
        self.passkey = f"{number:0{digits}}"
        return self._accept


class Phone:
    """One phone: its address, identity key and stored bonds survive `turn_off()`/`turn_on()`."""

    def __init__(self, adapter, address=None, private=False):
        self._adapter = adapter
        self.address = Address(address) if address else Address.generate_static_address()
        self.irk = secrets.token_bytes(16)
        self.keys = MemoryKeyStore()
        self.private = private
        self.device = None
        self.connection = None
        self.security_requests = 0  # Received on the current link.
        self._release = None

    async def turn_on(self):
        host, self._release = await self._adapter.open()
        config = DeviceConfiguration(
            name="phone",
            address=self.address,
            irk=self.irk,
            le_privacy_enabled=self.private,
            le_rpa_timeout=0,  # A new random address on every turn_on() instead.
        )
        self.device = Device(config=config, host=host)
        self.device.keystore = self.keys
        await asyncio.wait_for(self.device.power_on(), 5)

    async def turn_off(self):
        if self.device is None:
            return
        await self.disconnect()
        await self.device.power_off()
        self._release()
        self.device = None

    async def pump_identity(self):
        """Fixed address of the paired pump. It is only exchanged during pairing, never advertised."""
        return (await self.keys.get_resolving_keys())[0][1]

    def _is_paired_pump(self, address):
        resolver = self.device.address_resolver
        return address.is_resolvable and resolver is not None and resolver.resolve(address) is not None

    async def scan(self, seconds):
        """Return the advertisements seen from the pump, found by name or, once paired, by its identity key."""
        seen = []

        def on_advertisement(advertisement):
            name = advertisement.data.get(AdvertisingData.COMPLETE_LOCAL_NAME)
            if name == "InsuBox" or self._is_paired_pump(advertisement.address):
                seen.append(advertisement)

        self.device.on("advertisement", on_advertisement)
        await self.device.start_scanning(active=False, filter_duplicates=False)
        end = asyncio.get_running_loop().time() + seconds
        while asyncio.get_running_loop().time() < end and not seen:
            await asyncio.sleep(0.05)
        await self.device.stop_scanning()
        self.device.remove_listener("advertisement", on_advertisement)
        return seen

    async def scan_packets(self, seconds, active=True):
        """Collect advertising and scan response packets separately as Bumble advertisements."""
        packets = []

        def on_report(report):
            advertisement = Advertisement.from_advertising_report(report)
            if advertisement is not None:
                packets.append(advertisement)

        self.device.host.on("advertising_report", on_report)
        try:
            await self.device.start_scanning(active=active, filter_duplicates=False)
            await asyncio.sleep(seconds)
        finally:
            await self.device.stop_scanning()
            self.device.host.remove_listener("advertising_report", on_report)
        return packets

    async def connect(self, pump_address, timeout=8):
        """Connect, and like a real phone try once more when the first packets got lost on air."""
        if not await self._connect_once(pump_address, timeout):
            await self._connect_once(pump_address, timeout)
        return self.connection

    async def _connect_once(self, pump_address, timeout):
        """Returns False when the link was never established, which the controller reports a moment later."""
        self.security_requests = 0
        reasons = []

        def on_security_request(_auth_req):
            self.security_requests += 1

        def on_connection(connection):
            connection.on(connection.EVENT_SECURITY_REQUEST, on_security_request)
            connection.on(connection.EVENT_DISCONNECTION, reasons.append)

        # Listen from the first moment: the pump may ask before connect() returns.
        self.device.once("connection", on_connection)
        # Bumble has no timeout of its own while it looks for the current address of a paired pump.
        self.connection = await asyncio.wait_for(
            self.device.connect(pump_address, own_address_type=OwnAddressType.RANDOM, timeout=timeout), timeout + 1
        )
        await self.wait_disconnected(LINK_ESTABLISHMENT_SEC)
        return HCI_ErrorCode.CONNECTION_FAILED_TO_BE_ESTABLISHED_ERROR not in reasons

    async def disconnect(self):
        if self.connected:
            await self.connection.disconnect()
        self.connection = None

    @property
    def connected(self):
        return self.connection is not None and self.connection.handle in self.device.connections

    async def wait_disconnected(self, timeout):
        """Wait until the pump closes the link. Returns False if it stays up."""
        end = asyncio.get_running_loop().time() + timeout
        while self.connected:
            if asyncio.get_running_loop().time() > end:
                return False
            await asyncio.sleep(0.05)
        return True

    async def pair(self, accept=True, timeout=20):
        """Pair on the current link and return the passkey this phone showed."""
        prompt = _Prompt(accept)
        self.device.pairing_config_factory = lambda _: PairingConfig(
            sc=True, mitm=True, bonding=True, delegate=prompt
        )
        await asyncio.wait_for(self.connection.pair(), timeout)
        return prompt.passkey

    async def encrypt(self, timeout=8):
        await asyncio.wait_for(self.connection.encrypt(), timeout)

    async def characteristic(self, uuid):
        peer = Peer(self.connection)
        await asyncio.wait_for(peer.discover_services(), 10)
        for service in peer.services:
            await asyncio.wait_for(service.discover_characteristics(), 10)
            for characteristic in service.characteristics:
                if characteristic.uuid == uuid:
                    return characteristic
        raise AssertionError(f"pump has no characteristic {uuid}")

    async def read(self, uuid):
        return bytes(await asyncio.wait_for((await self.characteristic(uuid)).read_value(), 5))

    async def subscribe(self, uuid):
        """Switch on indications or notifications. Returns the characteristic and a queue with the values."""
        characteristic = await self.characteristic(uuid)
        values = asyncio.Queue()
        await asyncio.wait_for(characteristic.subscribe(values.put_nowait), 5)
        return characteristic, values

    async def write(self, uuid, value):
        characteristic = await self.characteristic(uuid)
        await asyncio.wait_for(characteristic.write_value(value, with_response=True), 5)
