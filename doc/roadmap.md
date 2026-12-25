# InsuBox Firmware Roadmap

Sequenced **criticality-first**: governance/CI → existing code & unit-test baseline → Class C safety core + `v0.3` hardware bring-up + IEC 60601-2-24 dosing verification → BLE/HMI/DFU → standalone Dexcom G7 + AID loop.

**Related Docs:** [Architecture](architecture.md) · [BLE Interface Spec](ble_interface_spec.md) · [Software Test Plan](test_plan.md) · Hardware PCB Repo (`jbr7rr/insubox-pcb`, *To be released*) · [Mechanical Housing Repo](https://github.com/jbr7rr/InsuBoxPump)

---

## Phase 0 — Governance, Docs Cleanup & CI Foundation

*Goal: Establish clean contributor guardrails, accurate living docs, and automated quality gates before major feature work.*

- [x] `CONTRIBUTING.md`: AI-assisted contribution policy, safety-critical coding rules, PR checklist.
- [x] Living Markdown documentation under `doc/` (`architecture.md`, `roadmap.md`, `ble_interface_spec.md`, `test_plan.md`) replacing stale Doxygen `.dox` pages; `Doxyfile` fixed (`PROJECT_NAME = "InsuBox"`).
- [x] CI (`.github/workflows/test_and_build.yml`): `clang-format --dry-run --Werror`, Twister/GTest coverage report artifact generation, and clinical build verification (`CONFIG_IB_SHELL=n`).

---

## Phase 1 — Existing Code Cleanup, Hardware-Driver Polish & Unit Test Baseline

*Goal: Bring existing Class C building blocks up to safety-critical standards, parameterize for 2/3-sensor hardware, and close unit-test blind spots.*

- [x] `primeTask` hardening (PR #18) and `1:50` motor support + 25 ms end-of-move coil hold (PR #19).
- [x] **Harden `EventDispatcher`:** Raise/configure `MAX_LISTENERS_PER_EVENT`, check all `subscribe()` return values across services, document thread/workqueue contract, verify ≥ 90% coverage.
- [x] **Refactor & unit-test `InsuBoxDevice`:** Inject `IMotor` / `IPosSensor` seams so bolus, prime, retract, homing, calibration, and fault recovery are unit-tested on `native_sim` to ≥ 90% coverage.
- [x] **`PosSensor` / `PosSensorMath` N-sensor support:** Scale-invariant, angle-weighted LUT matching supporting **2 or 3 collinear `TMAG5273` sensors** via Devicetree, plus gearbox axial end-play compensation (`≤ 0.05 mm`).
- [x] **Baseline coverage audit:** Audit `sfloat`, `Motor`, `PosSensorMath`, `HmiService`, and `ShellService` tests for branch coverage gaps and bring all Class C utilities/drivers to ≥ 90%.

---

## Phase 2 — Safety Core, `v0.3` Bring-Up & IEC 60601-2-24 Verification

*Goal: Deliver a verified, standalone, safety-gated open-loop insulin pump on `v0.3` hardware capable of passing IEC 60601-2-24 gravimetric bench verification.*

- [x] **Safety & Therapy Core inside `PumpService`:**
  - `SafetySupervisor` (max single bolus, max basal rate, max hourly delivery cap, primed/attached reservoir checks, active mode mutex, USB-C wear-interlock hook) — ≥ 95% line & branch coverage.
  - `BasalScheduler` (24 h basal profiles + TBR, midnight rollover, zero silent missed-tick catch-up boluses) — ≥ 90% coverage.
  - `IStorage` + `DeliveryLedger` (NVS/Flash persistence for limits, basal profiles, calibration LUT, 2-bit `DRV8426E` electrical phase, plunger state recovery, delivery/alarm/fault ring log).
- [ ] **`DRV8426E` Driver, Occlusion Detection & Safe State:**
  - `Drv8426eDriver` implementing PH/EN 2-bit Gray-code single-full-step sleep/wake (`0.00535 U/step`, `t_WAKE >= 1.2 ms`), phase persistence, and `nFAULT` IRQ latched/handled **before** asserting `nSLEEP = 0`.
  - Closed-loop step-vs-Hall discrepancy monitoring for real-time occlusion & mechanical stall detection + 3-sensor stray magnetic field anomaly checks.
  - Hardware watchdog (`WDT`) integration ensuring stepper driver defaults to safe disabled/sleep state on MCU hang or unexpected reset.
  - Unified `Annunciation` / alarm dispatch to `HmiService` (`Buzzer` + screen) and `ControlService` (BLE).
- [ ] **`insubox_v0_3` (`BM20C` / `nRF54LM20A`) Board Bring-Up & `PowerService`:**
  - Add Zephyr board definition (`boards/insubox/insubox_v0_3/`) with 3× `TMAG5273`, `DRV8426E`, `ST7789` `Q2` power gate, `BAT_MEAS` ADC, charger/`USB_VBUS` GPIOs, buzzer, buttons, and optional 8 MB SPI NOR flash.
  - Implement `PowerService` + `InsuBoxPowerDevice` (battery SoC & low/critical alarms, USB-C wear-interlock event, display sleep, Zephyr BLE light sleep targeting ≥ 3 days min / 5 days target).
- [ ] **Gravimetric Calibration & Bench Verification:**
  - Gravimetric fine-tuning of `FULL_STEPS_PER_UNIT` (`#10`) and IEC 60601-2-24 bolus/basal trumpet-curve & occlusion verification on `v0.3` PETG hardware.

---

## Phase 3 — BLE Companion Interface, HMI Safety UX & DFU

*Goal: Complete the user-facing pump experience (on-device HMI + phone BLE IDS + signed firmware updates).*

- [ ] **Complete `ControlService` & `BLEComm`:**
  - Full Bluetooth SIG **IDS** (Status, Status Changed, Annunciations, Features, Command Control Point, RACP/History Data), **CTS**, **DIS**, and **BAS**, with unit tests for malformed packets and state machines.
  - Custom **InsuBox Settings Service** (including Dexcom G7 pairing payload) and **IDAS** skeleton.
  - Mandatory BLE LE Secure Connections with MITM passkey confirmation and bonded-only therapy control.
- [ ] **HMI Safety UX & Visual Regression:**
  - Hold-to-confirm bolus, immediately cancellable bolus showing partial delivered amount, clear text+icon alarm screens, `Q2` display backlight sleep/wake.
  - `MockHmiDevice` behavioral tests + `native_sim` virtual framebuffer contact-sheet export for layout regression review.
- [ ] **Firmware Update (DFU):**
  - Signed MCUboot HS USB DFU (and optional BLE MCUmgr OTA evaluation) on `v0.3` with rollback protection.

---

## Phase 4 — Standalone AID Loop (Dexcom G7 + `AidService`)

*Goal: Layer direct CGM and automated insulin delivery cleanly on top of the verified open-loop pump without weakening safety bounds.*

- [ ] **Dexcom G7 Protocol Verification & `CgmService`:**
  - Verify exact G7 BLE discovery/authentication derivation (4-digit pairing code + serial/CRC) and finalize [BLE Interface Spec](ble_interface_spec.md).
  - Implement `CgmService` + `DexcomG7Device` (low-power BLE Central coexistence with phone peripheral on `nRF54LM20A`) + `VirtualCgmDevice`.
- [ ] **Pluggable `AidService` + Fault-Injection Simulation:**
  - Define `IAlgorithm` and implement initial standalone loop algorithm (simplified `oref0`/`oref1` baseline) issuing requests exclusively through `PumpService::SafetySupervisor`.
  - Build host / `native_sim` closed-loop fault-injection test suite (compression lows, CGM dropouts, occlusions, sensor noise) verifying `SafetySupervisor` bounds before any hardware loop testing.
