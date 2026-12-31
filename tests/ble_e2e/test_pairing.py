"""Who can reach the pump: pairing, bonding, reconnecting and refusing."""

import asyncio

import pytest
from bumble.att import ATT_Error
from bumble.core import AdvertisingData, ProtocolError
from bumble.hci import HCI_Error

from ble_common.phone import IDD_STATUS
from ble_common.steps import find_pump, pair, reconnect

pytestmark = pytest.mark.asyncio

WINDOW_SEC = 10  # CONFIG_IB_BT_PAIRING_WINDOW_SEC in tests/ble_test.conf
UNSECURED_SEC = 6  # CONFIG_IB_BT_UNSECURED_LINK_TIMEOUT_SEC in tests/ble_test.conf
REQUEST_WAIT_SEC = 1.5  # The pump sends its security request right after connecting.


async def test_pump_without_a_phone_is_silent(pump, new_phone):
    phone = await new_phone()
    assert not await phone.scan(3)


async def test_pairing_gives_access_to_ids(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    assert phone.connection.is_encrypted
    assert phone.connection.authenticated
    assert phone.connection.sc
    assert len(await phone.read(IDD_STATUS)) == 5


async def test_ids_is_refused_before_pairing(pump, new_phone):
    phone = await new_phone()
    await pump.open_pairing_window()
    await phone.connect(await find_pump(phone))
    with pytest.raises(ATT_Error):
        await phone.read(IDD_STATUS)


async def test_rejecting_on_the_pump_stops_pairing(pump, new_phone):
    phone = await new_phone()
    await pump.open_pairing_window()
    await phone.connect(await find_pump(phone))
    since = pump.mark()
    results = await asyncio.gather(phone.pair(), pump.answer_passkey(False, since), return_exceptions=True)
    assert isinstance(results[0], ProtocolError)
    await pump.wait_log(r"BT pairing failed, window [1-9]\d* s, bonded=0", since)
    assert await phone.wait_disconnected(3)


async def test_rejecting_on_the_phone_clears_the_prompt(pump, new_phone):
    phone = await new_phone()
    await pump.open_pairing_window()
    await phone.connect(await find_pump(phone))
    since = pump.mark()
    with pytest.raises(ProtocolError):
        await phone.pair(accept=False)
    await pump.wait_log(r"BT pairing failed", since)
    await pump.command("ib bt accept", r"No pending BT pairing request")


async def test_pairing_window_closes_by_itself(pump, new_phone):
    phone = await new_phone()
    await pump.open_pairing_window()
    since = pump.mark()
    await pump.wait_log(r"BT pairing closed, window 0 s, bonded=0", since, timeout=WINDOW_SEC + 3)
    await pump.wait_log(r"Advertising off", since)
    assert not await phone.scan(2)


async def test_unpaired_link_is_closed_after_a_while(pump, new_phone):
    phone = await new_phone()
    await pump.open_pairing_window()
    await phone.connect(await find_pump(phone))
    assert await phone.wait_disconnected(UNSECURED_SEC + 3)


async def test_known_phone_reconnects_without_pairing(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    await phone.disconnect()
    since = pump.mark()
    await reconnect(phone)
    assert len(await phone.read(IDD_STATUS)) == 5
    assert not [line for line in pump.log[since:] if "BT pairing request" in line]


async def test_pump_leaves_pairing_to_a_new_phone(pump, new_phone):
    """A security request makes Android show a second prompt."""
    phone = await new_phone()
    await pump.open_pairing_window()
    await phone.connect(await find_pump(phone))
    await asyncio.sleep(REQUEST_WAIT_SEC)
    assert phone.security_requests == 0


async def test_pump_leaves_pairing_to_a_phone_that_forgot_it(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    since = pump.mark()
    await phone.disconnect()
    await pump.wait_log(r"Advertising: known phone", since)  # Every restart of advertising changes the address.
    await phone.keys.delete_all()
    await pump.open_pairing_window()
    await phone.connect(await find_pump(phone))
    await asyncio.sleep(REQUEST_WAIT_SEC)
    assert phone.security_requests == 0


async def test_pump_asks_its_known_phone_to_encrypt(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    await phone.disconnect()
    await phone.connect(await phone.pump_identity())
    await asyncio.sleep(REQUEST_WAIT_SEC)
    assert phone.security_requests == 1


async def test_bonded_pump_does_not_reveal_what_it_is(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    await phone.disconnect()
    seen = await phone.scan(5)
    assert seen, "pump must stay reachable for its phone"
    data = seen[0].data
    assert data.get(AdvertisingData.COMPLETE_LOCAL_NAME) is None
    assert data.get(AdvertisingData.APPEARANCE) is None
    assert not int(data.get(AdvertisingData.FLAGS)) & AdvertisingData.Flags.LE_GENERAL_DISCOVERABLE_MODE


async def test_advertising_is_not_restarted_while_waiting(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    since = pump.mark()
    await phone.disconnect()
    await pump.wait_log(r"Advertising: known phone", since)
    await asyncio.sleep(2)
    # Compare timestamps: native_sim prints each log line twice.
    starts = {line[line.index("[") : line.index("]")] for line in pump.log[since:] if "Advertising:" in line}
    assert len(starts) == 1


async def test_phone_with_rotating_address_reconnects(pump, new_phone):
    phone = await new_phone(private=True)
    await pair(pump, phone)
    first_address = phone.device.random_address
    await phone.turn_off()
    await phone.turn_on()
    assert phone.device.random_address != first_address
    await reconnect(phone)
    assert len(await phone.read(IDD_STATUS)) == 5


async def test_pump_hides_its_fixed_address(pump, new_phone):
    phone = await new_phone()
    address = await pair(pump, phone)
    assert address.is_resolvable and address != await phone.pump_identity()
    await phone.turn_off()
    await pump.reboot()
    await phone.turn_on()
    seen = await phone.scan(5)
    assert seen, "a paired phone must still recognise the pump"
    assert seen[0].address.is_resolvable and seen[0].address != address


async def test_bond_survives_a_pump_restart(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    await phone.turn_off()
    await pump.reboot()
    await phone.turn_on()
    await reconnect(phone)
    assert len(await phone.read(IDD_STATUS)) == 5


async def test_unknown_phone_is_refused_when_window_is_closed(pump, new_phone):
    owner = await new_phone()
    await pair(pump, owner)
    await owner.disconnect()
    address = await find_pump(owner)
    await owner.turn_off()
    stranger = await new_phone()
    try:
        await stranger.connect(address, timeout=6)
    except Exception:  # Real controllers ignore the request, the simulated one connects first.
        return
    assert await stranger.wait_disconnected(3)


@pytest.mark.two_phones
async def test_failed_attempt_under_the_phones_address_keeps_the_bond(pump, new_phone):
    owner = await new_phone(address="F0:F1:F2:F3:F4:F5")
    await pair(pump, owner)
    await owner.disconnect()
    address = await find_pump(owner)
    await owner.turn_off()

    impostor = await new_phone(address="F0:F1:F2:F3:F4:F5")
    await impostor.connect(address)
    with pytest.raises(ProtocolError):
        await impostor.pair()
    assert await impostor.wait_disconnected(3)
    await impostor.turn_off()

    await owner.turn_on()
    await reconnect(owner)
    assert len(await owner.read(IDD_STATUS)) == 5


async def test_phone_that_forgot_the_pump_can_pair_again(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    await phone.disconnect()
    address = await find_pump(phone)
    await phone.keys.delete_all()

    await phone.connect(address)
    with pytest.raises(ProtocolError):
        await phone.pair()  # Not while the window is closed.
    assert await phone.wait_disconnected(3)

    await pair(pump, phone)
    assert len(await phone.read(IDD_STATUS)) == 5


@pytest.mark.two_phones
async def test_new_phone_replaces_the_connected_one(pump, new_phone):
    old = await new_phone()
    await pair(pump, old)
    new = await new_phone()
    await pair(pump, new)
    assert await old.wait_disconnected(3), "the old phone must lose its link"
    assert len(await new.read(IDD_STATUS)) == 5
    await new.disconnect()

    # Its stored key no longer works: the pump refuses the link before or during encryption.
    await old.connect(await old.pump_identity())
    with pytest.raises((HCI_Error, asyncio.CancelledError)):
        await old.encrypt()
    assert await old.wait_disconnected(3)


@pytest.mark.two_phones
async def test_failed_replacement_keeps_the_current_phone(pump, new_phone):
    current = await new_phone()
    await pair(pump, current)
    other = await new_phone()
    await pump.open_pairing_window()
    await other.connect(await find_pump(other))
    since = pump.mark()
    await asyncio.gather(other.pair(), pump.answer_passkey(False, since), return_exceptions=True)
    await pump.wait_log(r"BT pairing failed, window \d+ s, bonded=1", since)
    assert current.connected
    assert len(await current.read(IDD_STATUS)) == 5


async def test_forgetting_the_phone_makes_the_pump_silent(pump, new_phone):
    phone = await new_phone()
    await pair(pump, phone)
    await pump.command("ib bt forget", r"Forgetting 1 bonded phone")
    assert await phone.wait_disconnected(3)
    assert not await phone.scan(3)
