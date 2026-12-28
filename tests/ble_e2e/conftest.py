"""Fixtures for the BLE end-to-end tests. See README.md for the targets."""

import sys
from pathlib import Path

import pytest
import pytest_asyncio
from bumble.link import LocalLink

sys.path.insert(0, str(Path(__file__).parent))

from phone import HciAdapters, Phone, VirtualAdapter  # noqa: E402
from pump import SerialPump, VirtualPump  # noqa: E402

DEFAULT_FIRMWARE = Path(__file__).parents[2] / "build_ble_e2e/zephyr/zephyr.exe"


def pytest_addoption(parser):
    parser.addoption("--firmware", default=str(DEFAULT_FIRMWARE), help="native_sim executable to test")
    parser.addoption("--pump-port", help="serial port of a real InsuBox; needs --phone-hci")
    parser.addoption(
        "--phone-hci",
        action="append",
        default=[],
        help="Bumble transport of a real HCI adapter, e.g. serial:/dev/ttyACM0,1000000,rtscts. "
        "Give it twice to run the tests that need a second phone.",
    )


def pytest_configure(config):
    if bool(config.getoption("--pump-port")) != bool(config.getoption("--phone-hci")):
        raise pytest.UsageError("--pump-port and --phone-hci must be used together")


def pytest_collection_modifyitems(config, items):
    on_hardware = bool(config.getoption("--pump-port"))
    one_phone = on_hardware and len(config.getoption("--phone-hci")) < 2
    for item in items:
        if one_phone and "two_phones" in item.keywords:
            item.add_marker(pytest.mark.skip(reason="needs a second --phone-hci"))
        if on_hardware and "virtual_only" in item.keywords:
            item.add_marker(pytest.mark.skip(reason="needs the simulated pump or battery"))
        if not on_hardware and "hardware_only" in item.keywords:
            item.add_marker(pytest.mark.skip(reason="hardware only"))


@pytest.fixture
def link():
    return LocalLink()


@pytest_asyncio.fixture
async def pump(request, link, tmp_path):
    port = request.config.getoption("--pump-port")
    if port:
        target = SerialPump(port)
    else:
        target = VirtualPump(request.config.getoption("--firmware"), link, tmp_path / "flash.bin")
    try:
        await target.start()
        yield target
    finally:
        await target.stop()
        (tmp_path / "pump.log").write_text("\n".join(target.log))


@pytest_asyncio.fixture
async def new_phone(request, link):
    """Factory for phones that are switched on and cleaned up after the test."""
    hci = request.config.getoption("--phone-hci")
    adapter = HciAdapters(hci) if hci else VirtualAdapter(link)
    phones = []

    async def create(**options):
        phone = Phone(adapter, **options)
        phones.append(phone)
        await phone.turn_on()
        return phone

    yield create
    for phone in phones:
        await phone.turn_off()
    await adapter.close()
