# BLE End-to-End Tests

A test phone ([Bumble](https://google.github.io/bumble/)) pairs with the real firmware and checks who gets access. The same tests run on two targets:

| Target | Pump | Phone | Where |
|---|---|---|---|
| Virtual | `native_sim` build | Simulated controller | CI and locally |
| Hardware | InsuBox v0.2 or v0.3 test build | Devkit running Zephyr's `hci_uart` | Bench |

Tests marked `two_phones` need a second Bluetooth adapter on hardware: give `--phone-hci` twice. Tests marked `virtual_only` need the simulated pump or battery and never run on hardware.

> `tests/ble_test.conf` shortens the pairing timeouts and enables the shell. Never use this build on a worn pump.

The phone, pump, step helpers and fixtures live in `tests/ble_common`. Other BLE test suites share them. The product-level checks in this directory are separate from the SIG service cases in [`tests/ble_conformance/README.md`](../ble_conformance/README.md); together they are described in [`doc/test_plan.md`](../../doc/test_plan.md) §2.4.

## Coverage, results and bench status

The suite currently collects **63** tests: 15 marked `virtual_only` and 3 marked `two_phones`. Expected execution counts by target:

| Target | Collected | Executed | Skipped |
|---|---:|---:|---:|
| `native_sim` | 63 | 63 | 0 |
| Hardware, one `--phone-hci` | 63 | 45 | 18 (15 `virtual_only` + 3 `two_phones`) |
| Hardware, two `--phone-hci` adapters | 63 | 48 | 15 (`virtual_only`) |

CI runs the `ble-e2e-tests` job and uploads the `ble-e2e-results` artifact (`ble-e2e.xml` and `ble-e2e-out/**/pump.log`, retained 5 days) on every outcome. These are product-level regression checks, not the SIG conformance inventory.

**No physical hardware bench run is recorded for this suite in this repository.** The hardware counts above are expected collection/execution totals, not recorded passes. Keep formal verification evidence and traceability in the external DHF; do not copy private SIG content or private DHF identifiers into this repository.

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

The tests remove the paired phone from the pump. Keep the pump disconnected from any person. Build and flash the board-specific test image before running:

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

# InsuBox v0.3 test build (MCUboot sysbuild)
west build -d build_v03_e2e -b insubox_v0_3/nrf54lm20a/cpuapp --sysbuild app -- \
  -DOVERLAY_CONFIG="hw_insubox_headless.conf;shell.conf;$PWD/tests/ble_test.conf"
west flash -d build_v03_e2e

# Over-the-air bench build with virtual pump (no motor, reservoir, power or HMI hardware)
west build -d build_v03_ble_virtual -b insubox_v0_3/nrf54lm20a/cpuapp --sysbuild app -- \
  -DOVERLAY_CONFIG="shell.conf;$PWD/tests/ble_test.conf;$PWD/tests/ble_hw_virtual.conf"
west flash -d build_v03_ble_virtual

.venv-e2e/bin/pytest tests/ble_e2e --pump-port /dev/ttyACM2 \
  --phone-hci serial:/dev/ttyACM0,1000000,rtscts --phone-hci serial:/dev/ttyACM4,1000000,rtscts \
  --basetemp=ble-bench-e2e-out --junitxml=ble-bench-e2e.xml

# With tests/ble_hw_virtual.conf, add --virtual-pump to include virtual_only tests over real RF
.venv-e2e/bin/pytest tests/ble_e2e --pump-port /dev/ttyACM2 --virtual-pump \
  --phone-hci serial:/dev/ttyACM0,1000000,rtscts --phone-hci serial:/dev/ttyACM4,1000000,rtscts \
  --basetemp=ble-bench-e2e-out --junitxml=ble-bench-e2e.xml
```

Use the serial port (`--pump-port`) and flash method for the board under test. The v0.3 build uses MCUboot; first flash over SWD as shown, and subsequent updates over USB-C DFU as described in [`doc/usb_dfu.md`](../../doc/usb_dfu.md). `v0.3` HIL bring-up is still pending, so validate board, shell port and flash steps before recording v0.3 bench evidence. With one adapter, omit the second `--phone-hci`; the 3 `two_phones` tests skip. Runtime `pump.log` files are written in each test's pytest temporary folder. Use a fresh `--basetemp` directory or archive the previous `ble-bench-e2e-out` before a rerun; pytest clears the directory. Keep conformance and E2E basetemp directories separate so one suite cannot delete the other's logs.

### Pending bench run and evidence

An initial over-the-air `hardware_virtual` bench run on **InsuBox v0.2** (`insubox_rev_zero/esp32s3/procpu`, `f23efc59`, `shell.conf;tests/ble_test.conf;tests/ble_hw_virtual.conf`, Bumble `0.0.236`, two nRF HCI adapters `/dev/ttyACM0` and `/dev/ttyACM3`, `btsnoop` traces archived outside git) completed on 2027-01-02:

- **Result (`--virtual-pump`, 10m 33s):** 51 passed (including all 22 `test_pairing.py` tests with `two_phones`, all `test_time.py` tests, and battery notification tests), 13 failed.
- **Targeted rerun after `prepare_hardware_pump()` fix (`--virtual-pump`, 4m 29s):** 7 additional passed (including `test_stop_is_kept_after_a_restart`), 1 skipped (`test_pump_only_runs_after_a_time_zone_is_chosen`, expected without `--fresh-flash`), bringing total unique `hardware_virtual` passes on v0.2 to **58/64**. Of the remaining 5 failures, 1 (`test_delivered_insulin_is_counted`) was a 2-byte `sfloat` vs 4-byte `float32` decoder bug in the test (fixed), and 4 were shared-board state carryover (pump already primed, active bolus ID 1 still busy, or subsequent `still 51, expected 85`).
- **Root cause:** Initial 13 failures stopped at `AssertionError: still 51, expected 85` before delivery checks because `SerialPump` booted without a wall clock and did not call `SetClock` / `ResumeTherapy` before `PrimeRequest`. No pairing, RF, or multi-phone regressions were found.

No real-motor hardware bench run has been recorded yet. Use a dedicated pump with no patient connection and a test build only; never use a worn pump. Before running, record the metadata listed in the conformance bench procedure: date/operator, pump serial and board, firmware and test commits, build/overlay paths, Bumble version and requirement hash, HCI adapter firmware/serial, command line and any shortened timeouts. Save the JUnit XML, per-test `pump.log`, serial console log and HCI traces outside git and attach them to the external DHF verification record. Capture HCI traces by setting `BUMBLE_SNOOPER` before each pytest invocation as described in the conformance bench procedure; if a trace cannot be captured, record why and mark the bench evidence package incomplete.

The `virtual_only` cases need separate manual bench coverage because they prime the pump, change battery state, or deliver/cancel a bolus or TBR. Those follow-ups overlap the hardware-blocked conformance cases listed in [`tests/ble_conformance/README.md`](../ble_conformance/README.md#blocked-cases).
