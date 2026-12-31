"""Battery Service conformance tests from BAS.TS.p6."""

import asyncio

import pytest

from ble_common.ggit import (
    CCCD,
    PROP_NOTIFY,
    PROP_READ,
    AttChannel,
    CharacteristicSpec,
    find_characteristic,
    read_attribute,
    run_characteristic_ggit,
    run_service_ggit,
    write_characteristic_value,
)
from ble_common.phone import BATTERY_LEVEL, BATTERY_SERVICE
from ble_common.steps import pair, reconnect

pytestmark = pytest.mark.asyncio


def _valid_level(value: bytes) -> None:
    assert len(value) == 1, f"Battery Level is {len(value)} octets, expected 1"
    assert value[0] <= 100, f"Battery Level {value[0]} is above 100 percent"


async def _set_battery(pump, percent: int) -> None:
    await pump.command(
        f"ib dispatch BatteryStatus {percent} 1", r"Dispatched BatteryStatus"
    )


async def _bas_phone(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    return phone


def _cccd(located) -> int:
    matches = [descriptor for descriptor in located.descriptors if descriptor.uuid == CCCD]
    assert len(matches) == 1, f"expected one CCCD descriptor, found {len(matches)}"
    return matches[0].handle


async def _notification_or_none(channel: AttChannel, timeout: float = 2):
    connection = channel.connection
    disconnect = asyncio.Event()

    def on_disconnect(_reason):
        disconnect.set()

    connection.on(connection.EVENT_DISCONNECTION, on_disconnect)
    notification = asyncio.create_task(channel.notifications.get())
    disconnected = asyncio.create_task(disconnect.wait())
    try:
        done, _ = await asyncio.wait(
            {notification, disconnected},
            timeout=timeout,
            return_when=asyncio.FIRST_COMPLETED,
        )
        if notification in done:
            return notification.result()
        assert not disconnect.is_set(), "connection closed while waiting for Battery Level notification"
        return None
    finally:
        connection.remove_listener(connection.EVENT_DISCONNECTION, on_disconnect)
        for task in (notification, disconnected):
            if not task.done():
                task.cancel()
        await asyncio.gather(notification, disconnected, return_exceptions=True)


def _drain(channel: AttChannel) -> None:
    while not channel.notifications.empty():
        channel.notifications.get_nowait()


@pytest.mark.tc("BAS/SR/SGGIT/SER/BV-01-C")
async def test_BAS_SR_SGGIT_SER_BV_01_C(pump, new_phone):
    """BAS.TS.p6 §4.3 Table 4.2; BAS 1.1 §2. Battery Service is a primary service with Battery Level."""
    # setup
    phone = await _bas_phone(pump, new_phone)
    channel = AttChannel(phone.connection)
    # procedure: GATT.TS.p26 §6.3.1 SGGIT/SER
    result = await run_service_ggit(
        channel,
        BATTERY_SERVICE,
        unique=False,
        mandatory_characteristics=(BATTERY_LEVEL,),
    )
    # verdict
    assert result.instances
    assert result.discovered_ranges == [
        (instance.start_handle, instance.end_handle) for instance in result.instances
    ]


@pytest.mark.tc("BAS/SR/SGGIT/CHA/BV-13-C")
async def test_BAS_SR_SGGIT_CHA_BV_13_C(pump, new_phone):
    """BAS.TS.p6 §4.3 Table 4.2; BAS 1.1 §3.1. Battery Level has Read/Notify properties and one-octet value."""
    # setup
    phone = await _bas_phone(pump, new_phone)
    await _set_battery(pump, 60)
    channel = AttChannel(phone.connection)
    spec = CharacteristicSpec(
        uuid=BATTERY_LEVEL,
        properties=PROP_READ | PROP_NOTIFY,
        value_length=1,
        unique=True,
        validate_value=_valid_level,
    )
    # procedure: GATT.TS.p26 §6.3.2 SGGIT/CHA
    results = await run_characteristic_ggit(channel, BATTERY_SERVICE, spec)
    # verdict
    assert len(results) == 1
    result = results[0]
    assert result.value is not None
    _valid_level(result.value)
    cccd = [descriptor for descriptor in result.descriptors if descriptor.uuid == CCCD]
    assert len(cccd) == 1
    assert cccd[0].value is not None and len(cccd[0].value) == 2


@pytest.mark.virtual_only
@pytest.mark.tc("BAS/SR/CON/BV-01-C")
async def test_BAS_SR_CON_BV_01_C(pump, new_phone):
    """BAS.TS.p6 §4.6.1. Notifications can be enabled and disabled; enabling sends a Battery Level notification."""
    # setup
    phone = await _bas_phone(pump, new_phone)
    await _set_battery(pump, 60)
    channel = AttChannel(phone.connection)
    located = await find_characteristic(channel, BATTERY_SERVICE, BATTERY_LEVEL)
    assert len(located) == 1
    char = located[0]
    cccd = _cccd(char)
    # procedure
    await write_characteristic_value(channel, cccd, b"\x01\x00")
    notification = await _notification_or_none(channel)
    assert notification is not None, "no Battery Level notification after enabling notifications"
    assert notification[0] == char.declaration.value_handle
    _valid_level(notification[1])
    await write_characteristic_value(channel, cccd, b"\x00\x00")
    _drain(channel)
    await _set_battery(pump, 58)
    await asyncio.sleep(0.5)
    # verdict
    assert channel.notifications.empty(), "Battery Level kept notifying after notifications were disabled"


@pytest.mark.virtual_only
@pytest.mark.tc("BAS/SR/CN/BV-01-C")
async def test_BAS_SR_CN_BV_01_C(pump, new_phone):
    """BAS.TS.p6 §4.6.2 Table 4.6; BAS 1.1 §3.1.1. A Battery Level change is notified with the new value."""
    # setup
    phone = await _bas_phone(pump, new_phone)
    await _set_battery(pump, 60)
    channel = AttChannel(phone.connection)
    located = await find_characteristic(channel, BATTERY_SERVICE, BATTERY_LEVEL)
    assert len(located) == 1
    char = located[0]
    await write_characteristic_value(channel, _cccd(char), b"\x01\x00")
    await asyncio.sleep(0.2)
    _drain(channel)
    # procedure
    before = await read_attribute(channel, char.declaration.value_handle)
    next_level = 42 if before != bytes([42]) else 43
    await _set_battery(pump, next_level)
    notification = await channel.next_notification(3)
    # verdict
    assert notification[0] == char.declaration.value_handle
    _valid_level(notification[1])
    assert notification[1] != before
    assert notification[1] == bytes([next_level])


@pytest.mark.virtual_only
@pytest.mark.tc("BAS/SR/CN/BV-21-C")
async def test_BAS_SR_CN_BV_21_C(pump, new_phone):
    """BAS.TS.p6 §4.6.3 Table 4.7; BAS 1.1 §3.1.1. A bonded reconnect notifies a missed Battery Level change."""
    # setup: bonded phone with notifications configured
    phone = await _bas_phone(pump, new_phone)
    await _set_battery(pump, 60)
    channel = AttChannel(phone.connection)
    located = await find_characteristic(channel, BATTERY_SERVICE, BATTERY_LEVEL)
    assert len(located) == 1
    char = located[0]
    value_handle = char.declaration.value_handle
    await write_characteristic_value(channel, _cccd(char), b"\x01\x00")
    await asyncio.sleep(0.2)
    _drain(channel)
    # procedure: change while connected, then disconnect, change, reconnect
    await _set_battery(pump, 55)
    first = await channel.next_notification(3)
    assert first[0] == value_handle
    _valid_level(first[1])
    assert first[1] == bytes([55])
    await phone.disconnect()
    await _set_battery(pump, 45)
    channels: list[AttChannel] = []
    phone.device.on("connection", lambda connection: channels.append(AttChannel(connection)))
    await reconnect(phone)
    second = await channels[-1].next_notification(5)
    # verdict
    assert second[0] == value_handle
    _valid_level(second[1])
    assert second[1] == bytes([45])


class _FakeConnection:
    EVENT_DISCONNECTION = "disconnection"

    def __init__(self):
        self.listeners = []

    def on(self, event, listener):
        self.listeners.append((event, listener))

    def remove_listener(self, event, listener):
        self.listeners.remove((event, listener))

    def disconnect(self):
        for event, listener in list(self.listeners):
            if event == self.EVENT_DISCONNECTION:
                listener(None)


class _FakeChannel:
    def __init__(self, connection):
        self.connection = connection
        self.notifications = asyncio.Queue()


async def test_notification_wait_separates_timeout_from_disconnect():
    connection = _FakeConnection()
    channel = _FakeChannel(connection)
    assert await _notification_or_none(channel, timeout=0.01) is None
    assert connection.listeners == []

    waiting = asyncio.create_task(_notification_or_none(channel, timeout=1))
    await asyncio.sleep(0)
    connection.disconnect()
    with pytest.raises(AssertionError, match="connection closed while waiting"):
        await waiting
    assert connection.listeners == []
