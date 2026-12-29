# InsuBox Software Test Plan

This document describes the automated software verification strategy run locally and in CI on `native_sim/native/64`.

**Related Docs:** [Architecture](architecture.md) · [Roadmap](roadmap.md) · [Contributing](../CONTRIBUTING.md)

---

## 1. Software Safety Classification & Coverage Targets

InsuBox follows an IEC 62304-aligned criticality split:

| Safety Class | Components | Unit Test Coverage Target | Verification Depth |
|---|---|---|---|
| **Class C** (Safety-Critical Core) | `PumpService` (`SafetySupervisor`, `BasalScheduler`, `DeliveryLedger`, `AlarmAudioManager`, `TimeZoneManager`), `InsuBoxDevice`, `Motor`, `Drv8426eDriver`, `PosSensor`, `PosSensorMath`, `Buzzer`, `EventDispatcher`, `sfloat`, `IStorage` ledger logic, Watchdog/Safe-Boot | **≥ 90% line & branch** (≥ 95% on `SafetySupervisor` & dosing math) | GTest/GMock unit tests on `native_sim`, static checks, fault-injection tests, HIL/bench verification, mandatory human code review |
| **Class B** (Non-Bypassing Control/UI/Comms) | `ControlService` (`bt_ids`, `bt_cts`, `bt_bas`, Settings/IDAS), `BLEComm`, `HmiService`, `InsuBoxHmiDevice`, `PowerService`, `CgmService`, `AidService`, `DfuService` | **≥ 80% line & branch** (≥ 90% on alarm paths, BLE parsers, G7/AID boundary) | Unit tests, malformed-packet tests, HMI virtual framebuffer regression checks, hardware E2E tests |
| **Class A** (Dev/Bench Only) | `ShellService`, `InsuBoxDeviceShell`, `Virtual*Device` | Best-effort | Tested on `native_sim`; **compiled out** of clinical/release configs (`CONFIG_IB_SHELL=n`), verified in CI |

---

## 2. Automated Verification Gates (CI & Local)

### 2.1 Code Formatting (`clang-format`)

All C/C++ files under `app/`, `include/`, `lib/`, and `tests/` must conform to `.clang-format` using **`clang-format==23.1.8`** (`pip install clang-format==23.1.8`):

```bash
find app include lib tests -type f \( -name '*.c' -o -name '*.cpp' -o -name '*.h' -o -name '*.hpp' \) -print0 \
  | xargs -0 clang-format --dry-run --Werror
```

### 2.2 Unit Tests (`./run_tests.sh` / `west twister`)

Unit tests use **GoogleTest / GMock** executed via `./run_tests.sh` (with `ccache`) or **Zephyr Twister** on `native_sim/native/64`:

```bash
# Run all unit test suites locally (with ccache, no coverage)
./run_tests.sh

# Fast incremental build and run for a single module
./run_tests.sh <module_name>

# Run all unit test suites via Twister directly
west twister -T tests --integration --clobber-output
```

### 2.3 Code Coverage (`gcovr` — Matches CI)

Generate line and branch coverage reports via Twister + `gcovr`:

```bash
west twister -T tests -p native_sim/native/64 --coverage --coverage-tool gcovr --coverage-basedir . --clobber-output
```

HTML and summary reports are emitted under `twister-out/coverage/` and uploaded as CI artifacts on every PR.

### 2.4 BLE End-to-End Tests

`tests/ble_e2e` runs the real `native_sim` firmware against a simulated phone, with no radio, on every PR. The same tests run against an InsuBox on a bench with a Bluetooth devkit. See [`tests/ble_e2e/README.md`](../tests/ble_e2e/README.md).

### 2.5 Build & Clinical Config Segregation Checks

CI verifies clean compilation of:
1. **`native_sim/native/64` application build** (`app/prj.conf` — default clinical-style config with `CONFIG_IB_SHELL=n` verified in generated `.config`).
2. **Hardware target builds** (`insubox_rev_zero/esp32s3/procpu` and `insubox_v0_3/nrf54lm20a/cpuapp` with `--sysbuild`).

---

## 3. Writing New Unit Tests

- Place tests in `tests/lib/<module>/` and mocks in `tests/lib/<module>/mocks/`.
- Inject mocked `IDevice` interfaces via the service's dependency-injection constructor (e.g., `HmiService(EventDispatcher &, IHmiDevice &)`).
- Always cover:
  - Normal happy-path behavior
  - Boundary values (zero, negative, `NaN`, max limits, rollover)
  - Fault / error-return paths (driver `nFAULT`, sensor mismatch, listener overflow, malformed packets, brownout recovery)
