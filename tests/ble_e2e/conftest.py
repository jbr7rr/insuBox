"""Fixtures for the BLE end-to-end tests. See README.md for the targets."""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parents[1]))

from ble_common.fixtures import (  # noqa: E402
    link,
    new_phone,
    pump,
    pytest_addoption,
    pytest_collection_modifyitems,
    pytest_configure,
)
