# InsuBox Firmware Architecture

**Target RTOS / Language:** Vanilla Zephyr RTOS (`v4.5.0`), C++17 (no exceptions, no RTTI)  
**Related Docs:** [Roadmap](roadmap.md) · [USB-C Firmware Updates](usb_dfu.md) · [BLE Interface Spec](ble_interface_spec.md) · [Software Test Plan](test_plan.md) · [Contributing](../CONTRIBUTING.md)

> **Implementation Status:** This document describes both the **implemented** architecture and the remaining **planned** work (marked **Implemented** vs. **Planned — Phase X**).
> - **Implemented & unit-tested on `native_sim`:** `PumpService` (`SafetySupervisor`, `BasalScheduler`, `DeliveryLedger`, `AlarmAudioManager`, `TimeZoneManager`), `Drv8426eDriver`, `PowerService`, `DfuService`, `ControlService` (IDS/CTS/DIS/BAS + history export), and `HmiService` + `InsuBoxHmiDevice`.
> - **Implemented & exercised via BLE E2E (`tests/ble_e2e`):** `BLEComm` and `ControlService` pairing, bonding, IDS commands, and history export on `native_sim`.
> - **Implemented & CI-compiled for hardware:** `insubox_v0_3` board DTS, `Watchdog`, and MCUboot `--sysbuild` image.
> - **Pending:** `v0.3` HIL bring-up, gravimetric verification, closed-loop occlusion/stray-field checks, and custom IDAS/Settings services.

---

## 1. Core Architectural Principles

1. **Service & Device Layering** *(Implemented)*
   - Hardware-backed domains with multiple implementations (`PumpService`/`IPumpDevice`, `PowerService`/`IPowerDevice`, `HmiService`/`IHmiDevice`) split policy (Service) from hardware or virtual drivers (`IDevice`, selected via Kconfig in production or constructor-injected in unit tests).
   - Services with a single Zephyr-native backend avoid redundant `IDevice` wrappers: `ControlService` calls `InsulinDeliveryDevice` (`bt_ids`), `bt_cts`, and `bt_bas` directly; `BLEComm` is a static connection/pairing manager; `DfuService` uses free C transport functions; `ShellService` is dev/bench only.
2. **Peer-to-Peer `EventDispatcher` (No Central `Controller`)** *(Implemented)*
   - Services never call each other directly; all inter-service communication uses typed plain-struct events on `EventDispatcher` (`include/events/EventDispatcher.h`), enforced in CI by `scripts/check_architecture_boundaries.py`.
   - `PumpService` broadcasts therapy state, operational state, and active/snoozed annunciations in a single authoritative `PumpTherapySnapshot` event.
   - **Concurrency contract:** `dispatch()` invokes listeners **synchronously in caller context** and returns when all listeners finish. Long-running I/O, UI rendering, or motor actuation run on workqueues, though synchronous listeners that take a shared mutex (such as `PumpService::mMutex`) can still wait if another thread holds that mutex across flash persistence:
     - `PumpService` runs a single dedicated `k_work_q` (shared worker, no preemption between its items) fed by a critical `mCommandQueue` (`k_msgq`), a non-critical `mHistoryPageQueue` (`k_msgq`), and three non-critical `k_work` items (`mHmiAudioWork`, `mSnapshotWork`, `mHistoryPageWork`). Emergency `StopBolus` and USB-attached interlock handlers notify `IPumpDevice` immediately upon event arrival before queuing follow-up work.
     - `HmiService` owns an instance `mWorkQueue` (`k_work_q`) shared with `InsuBoxHmiDevice`.
     - `BLEComm`, `ControlService`, and `InsuBoxPowerDevice` (USB IRQ debounce and polling) share `k_sys_work_q`; `ControlService` (`InsulinDeliveryDevice`) occasionally calls `settings_save_one()` on `k_sys_work_q` when reserving a new annunciation ID block, which can briefly delay sibling `k_sys_work_q` work.
   - **Memory contract:** Subscriptions occur during initialization only (no dynamic allocation after init). Listener capacity (`MAX_LISTENERS_PER_EVENT = 8`) and checked `subscribe()` returns are enforced across services.
3. **Two-Tier Defense in Depth for Insulin Delivery (IEC 62304 Class C Core)** *(Tier 1 Implemented; Tier 2 Partial)*
   - **Tier 1 — Inside `PumpService` (`SafetySupervisor` + `BasalScheduler` + `DeliveryLedger` + `AlarmAudioManager`, Implemented):** Acts as the single non-bypassable gatekeeper for all therapy requests (`BolusRequest`, `TempBasalRequest`, `BasalProfileUpdate`, `PrimeRequest`, `RetractRequest`, `CalibrateRequest`, `StopBolus`), enforcing clinical and operational limits (max single bolus, max basal rate, max hourly delivery cap, primed/attached reservoir state, active mode mutex, clock-jump detection, USB-C wear-interlock policy) before invoking `IPumpDevice`. Full pharmacokinetic IOB modeling belongs in `AidService` (Phase 4).
   - **Tier 2 — Inside `IPumpDevice` (`InsuBoxDevice`, Partial — Phase 2):** Enforces physical and mechanical invariants (reservoir travel clamping, `DRV8428` `nFAULT` abort, `DRV8426E` PH/EN `nFAULT` latch before `nSLEEP = 0`, N-sensor Devicetree `TMAG5273` support, and persisted gearbox axial end-play compensation are **Implemented**; closed-loop occlusion detection and stray magnetic field sanity checks are **Planned — Phase 2**).
   - Because raw actuation commands never appear on `EventDispatcher`, upper services (`HmiService`, `ControlService`, `AidService`, `ShellService`) cannot bypass `SafetySupervisor`.
4. **Devicetree-Portable Hardware Strategy**
   - Application and device logic rely strictly on Zephyr APIs and Devicetree (no vendor-SDK calls in shared code).
   - **Board progression:**
     - `insubox_rev_zero` (`ESP32-S3`, `DRV8428`, 2× `TMAG5273`) — **Implemented** (interim bench rig; becomes legacy/best-effort once `v0.3` is brought up).
     - `insubox_v0_3` (`Fanstel BM20C` / `nRF54LM20A`, `DRV8426E` PH/EN single-full-step `0.00535 U/step` on `1:50` motor, 3× `TMAG5273` `x2` at `9.0 mm` pitch, `TPS3421` 2-button hardware reset, `ST7789` display `Q2` power gate, `BAT_MEAS` ADC, Power PCB with `USB_VBUS` detect, MCUboot dual-slot HS USB DFU/MCUmgr) — **Implemented** (board DTS, drivers, and `--sysbuild` CI build; HIL bring-up pending PCB arrival).
     - `native_sim/native/64` — **Implemented** (primary CI, unit-test, and simulation target).
   - Parameterizing `PosSensor` / `PosSensorMath` for **N collinear sensors (2 or 3)** via Devicetree is **Implemented**.

---

## 2. System Component Diagram

![InsuBox component architecture](diagrams/architecture.svg)

*Source: `doc/diagrams/architecture.puml`. After editing it, re-export the SVG with `plantuml -charset UTF-8 -tsvg doc/diagrams/architecture.puml` and commit both files.*

---

## 3. Subsystem Overview & Status

### `PumpService` & `IPumpDevice` (Class C)
- **`PumpService` (Safety Core Implemented):**
  - `SafetySupervisor` *(Implemented)*: Pure C++ policy gate with injectable clock (`IClock`) and configurable clinical limits.
  - `BasalScheduler` *(Implemented)*: 24 h basal profiles and TBR with deterministic midnight rollover, capped busy-carryover, quantization residual feedback, and zero silent missed-tick catch-up boluses.
  - `AlarmAudioManager` & `ActiveAnnunciations` *(Implemented)*: Owns authoritative active/snoozed annunciations (broadcast inside `PumpTherapySnapshot`), critical alarm cadence on the Class C `Buzzer`, and non-critical UI chime requests (`HmiAudioRequest`) from `HmiService`.
  - `TimeZoneManager` *(Implemented)*: Persists and applies local timezone offsets.
  - `DeliveryLedger` & `IStorage` / `NvsStorage` *(Implemented)*: Single-pass (`IStorage::loadAll()`) NVS/Flash persistence for confirmed delivered insulin, safety limits, basal profiles, plunger state, mid-bolus brownout reconciliation, and append-only delivery/alarm/fault ring log.
- **`InsuBoxDevice` + `Motor` + `PosSensor` + `Buzzer` (Implemented; HIL occlusion & stray-field checks Planned — Phase 2):**
  - `Drv8428Driver` + `Motor` *(Implemented)*: Stepper control with ramp timing, coil hold, and `nFAULT` abort (`rev_zero`).
  - `Drv8426eDriver` *(Implemented)*: PH/EN 2-bit Gray-code single-full-step sleep/wake (`0.00535 U/step` on `1:50` motor, `t_WAKE >= 1.2 ms`), direct Zephyr `settings` phase persistence (`"ib/phase"`), and `nFAULT` IRQ (`P3.03`) latched/handled **before** asserting `nSLEEP = 0`.
  - `PosSensor` / `PosSensorMath` *(N-sensor 2/3-sensor DT support, direct Zephyr `settings` LUT persistence `"ibs/posLUT"`, and end-play compensation Implemented; occlusion & stray-field detection Planned — Phase 2)*.
  - Explicit Hall sensor calibration *(Implemented)*: Retract only homes the plunger. A `CalibrateRequest` (HMI **Calibrate Sensor** or shell `ib calibrate`) runs the full-stroke sweep only when the device reports the plunger retracted (`PumpStatus::retracted`, set by a good retract, cleared by any motion). Stop restores the saved LUT. A failed sweep (stall, sensor error, self-test, motor fault) deletes the saved LUT (fail closed). `PosLutStore` saves a sweep marker (`ibs/calPending`) before the sweep moves; if that write fails, calibration is refused with `STORAGE_FAULT`. While the marker is stored, boot does not load the saved LUT. Only a pass or a deliberate Stop removes it, so a failed sweep cannot leave a rejected LUT that loads after a reboot, even if every later write fails. A power loss mid-sweep therefore boots uncalibrated (fail closed). If the deletion after a failed sweep fails, the result is `STORAGE_FAULT` and the LUT stays blocked until a sweep passes. Pass and non-motor failures end with an automatic retract. Stop is counted in a stop sequence that the retract and calibration compare before and right after every move, so a Stop between steps, during a Hall read, or between the sweep and the closing retract is never lost. The result is sent as `CalibrationFinished` with `plungerRetracted`; the HMI only tells the user to insert the reservoir when that is true.
  - `Buzzer` *(Implemented)*: Differential PWM audio driver under `lib/pump/insubox/buzzer/` controlled exclusively through `IPumpDevice`.
  - Hardware watchdog (`Watchdog`, `WDT`) *(Implemented)*: Ensures stepper driver defaults to disabled (`nSLEEP = 0`) on MCU hang or unexpected reset.

### `PowerService` & `IPowerDevice` (Class B — Implemented)
- `InsuBoxPowerDevice` + `VirtualPowerDevice` behind `IPowerDevice`.
- Samples `BAT_MEAS` ADC (1S 18650 SoC curve) with low/critical battery hysteresis alarms.
- Decodes `CHRG_PG`/`CHRG_STAT` fail-closed and publishes `UsbConnectionStateChanged` to drive the `HAZ-010` USB-C wear-interlock in `PumpService`.
- Display sleep (`Q2` backlight power gate) is implemented; `nRF54LM20A` Zephyr PM/BLE light-sleep tuning is pending `v0.3` hardware.

### `DfuService` & MCUboot USB-C Updates (Class B — Implemented, HW HIL Pending `v0.3`)
- Coordinates HMI-gated in-app USB-C MCUmgr (`EnterUpdateModeRequest` / `UpdateModeStatusEvent`) and MCUboot boot-image self-confirmation (`confirmBootImage()` after `Watchdog`, `PumpService`, and `PowerService` init succeed).
- Clinical builds keep the USB CDC-ACM MCUmgr transport disabled at boot (`CONFIG_CDC_ACM_SERIAL_INITIALIZE_AT_BOOT=n`) and refuse entry while insulin delivery is active (fault lockouts still permit firmware updates). Optional `CONFIG_IB_DEBUG_USB_DFU_AUTO` allows bench auto-DFU and is blocked from clinical builds by CI.
- `insubox_v0_3` uses Zephyr `sysbuild` + MCUboot dual-slot swap (`boot_partition = 62 kB`, `slot0`/`slot1 = 968 kB` each, `storage_partition = 36 kB` NVS preserved across updates) with ECDSA-P256 signing and button-hold (`S1`) / empty-`slot0` USB DFU recovery (`dfu-util`). See [USB-C Firmware Updates](usb_dfu.md).

### `HmiService` & `IHmiDevice` (Class B — Implemented)
- `HmiService`, `InsuBoxHmiDevice` (`ST7789`/LVGL + buttons, modular `lib/hmi/insubox/ui/` screens with per-screen `ViewState`), `VirtualHmiDevice`, hold-to-confirm bolus and **Calibrate Sensor** (calibration progress badge and result notice), cancellable bolus with partial delivered amount, priority alarms, recovery menu, `Q2` display backlight sleep, and `native_sim` virtual framebuffer regression tests are **Implemented**.
- `HmiService` owns no buzzer hardware; it requests UI chimes via `HmiAudioRequest` on `EventDispatcher`, which `PumpService::AlarmAudioManager` plays only when no higher-priority alarm is active.

### `ControlService` & `BLEComm` (Class B/C — Implemented; IDAS and Settings Planned, Phase 3)
- `BLEComm` owns BLE connections, pairing/passkey flow, and bonds only (`CONFIG_BT_SMP_ENFORCE_MITM=y`), publishing decoupled events via `include/ble/BleServiceMessages.h`.
- `ControlService` registers static Zephyr GATT services directly (`InsulinDeliveryDevice`/`bt_ids`, `bt_cts`, `bt_bas`) and coordinates with `BLEComm` only through `EventDispatcher`.
- Phone pairing window, single bonded phone and bonded-only advertising are **Implemented** (see [Phone Access](ble_interface_spec.md#phone-access)).
- Bluetooth SIG **IDS** status and commands (bolus, temp basal, basal profile, stop/resume, alarms) and history export, **CTS**, **DIS** and **BAS** are **Implemented**.
- The history export reads `DeliveryLedger` through `PumpService`, up to 16 entries at a time (`RequestHistoryPage`, `HistoryPage`). Commands, basal and alarms run in between. `IdsHistoryCodec` turns the entries into IDS records; the pump stores nothing extra for it.
- Custom **IDAS** and **InsuBox Settings** services are **Planned — Phase 3** (see [BLE Interface Spec](ble_interface_spec.md)).

### `CgmService` & `AidService` (Class B — Planned, Phase 4)
- **`CgmService`:** Direct on-pump BLE Central connection to **Dexcom G7** (no G6 support) behind `ICgmDevice`, using the Zephyr BLE stack directly within its boundaries while coordinating connection state with `BLEComm`, paired with `VirtualCgmDevice` for `native_sim` fault-injection tests.
- **`AidService`:** Pluggable `IAlgorithm` (starting from a simplified `oref0`/`oref1`-inspired baseline) issuing bounded temp-basal/micro-bolus requests exclusively through `PumpService::SafetySupervisor`.

### `ShellService` (Class A — Implemented, Dev/Bench Only)
- Provides interactive bench and calibration shell commands (`app/shell.conf`).
- Strictly compiled out of clinical/release builds (`CONFIG_IB_SHELL=n`), verified automatically in CI.

---

## 4. Build & Configuration Layers

| Config File | Purpose |
|---|---|
| `app/prj.conf` | Base clinical configuration (BLE, SMP/MITM, NVS/settings, C++17, `CONFIG_IB_*` modules, `WRN`-level logging, `CONFIG_IB_SHELL=n` by default) |
| `app/hw_insubox.conf` | Hardware overlay enabling `InsuBoxDevice` pump, `PowerService`, `ST7789`/LVGL HMI drivers, `CONFIG_LTO=y`, and LVGL/clib flash optimizations |
| `app/hw_insubox_headless.conf` | Hardware overlay without display |
| `app/boards/insubox_v0_3_nrf54lm20a_cpuapp.conf` | `v0.3` app overlay enabling `DfuService`, MCUboot image manager, and on-demand USB HS CDC-ACM MCUmgr |
| `app/sysbuild.cmake` & `app/sysbuild/mcuboot_insubox_v0_3.conf` | `v0.3` MCUboot dual-slot ECDSA-P256 + USB DFU recovery configuration and dev-key build warning |
| `app/debug.conf` | Composable debug/diagnostics overlay enabling `INF`-level logging, `THREAD_ANALYZER`, and `SYS_HEAP_RUNTIME_STATS` (works with or without `app/shell.conf`) |
| `app/shell.conf` | Composable dev/bench overlay enabling `CONFIG_IB_SHELL=y` and motor shell commands |
| `app/boards/native_sim.conf` | `native_sim/native/64` overlay using virtual pump & HMI devices with verbose logging |
