# BLE End-to-End Tests

A test phone ([Bumble](https://google.github.io/bumble/)) pairs with the real firmware and checks who gets access. The same tests run on two targets:

| Target | Pump | Phone | Where |
|---|---|---|---|
| Virtual | `native_sim` build | Simulated controller | CI and locally |
| Hardware | InsuBox v0.2 | Devkit running Zephyr's `hci_uart` | Bench |

Tests marked `two_phones` need a second Bluetooth adapter on hardware: give `--phone-hci` twice. Tests marked `virtual_only` need the simulated pump or battery and never run on hardware.

> `tests/ble_test.conf` shortens the pairing timeouts and enables the shell. Never use this build on a worn pump.

The phone, pump, step helpers and fixtures live in `tests/ble_common`. Other BLE test suites share them.

## Setup

```bash
python3 -m venv .venv-e2e
.venv-e2e/bin/pip install -r tests/ble_e2e/requirements.txt
```

## Virtual

```bash
west build -d build_ble_e2e -b native_sim/native/64 app -- \
  -DOVERLAY_CONFIG="boards/native_sim.conf;shell.conf;$PWD/tests/ble_test.conf" \
  -DCONFIG_SDL_DISPLAY_USE_HARDWARE_ACCELERATOR=n
.venv-e2e/bin/pytest tests/ble_e2e -n 4
```

## Hardware

The tests remove the paired phone from the pump. Keep the pump disconnected from a body.

```bash
# Devkit as the phone's radio (once)
west build -d build_hci -b nrf52dk/nrf52832 ../zephyr/samples/bluetooth/hci_uart
west flash -d build_hci

# Optional second phone: an nRF5340 DK needs firmware on both cores
west build -d build_hci53_net -b nrf5340dk/nrf5340/cpunet ../zephyr/samples/bluetooth/hci_ipc
west build -d build_hci53_app -b nrf5340dk/nrf5340/cpuapp ../zephyr/samples/bluetooth/hci_uart
west flash -d build_hci53_net
west flash -d build_hci53_app

# InsuBox v0.2 without display
west build -d build_v02_e2e -b insubox_rev_zero/esp32s3/procpu --sysbuild app -- \
  -DOVERLAY_CONFIG="hw_insubox_headless.conf;shell.conf;$PWD/tests/ble_test.conf"
west flash -d build_v02_e2e --esp-device /dev/ttyACM2

.venv-e2e/bin/pytest tests/ble_e2e --pump-port /dev/ttyACM2 \
  --phone-hci serial:/dev/ttyACM0,1000000,rtscts --phone-hci serial:/dev/ttyACM4,1000000,rtscts
```

Each test writes the pump's log to `pump.log` in its pytest temporary folder.
