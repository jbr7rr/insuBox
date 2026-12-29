# InsuBox Firmware Architecture

**Target RTOS / Language:** Vanilla Zephyr RTOS (`v4.5.0`), C++17 (no exceptions, no RTTI)  
**Related Docs:** [Roadmap](roadmap.md) · [USB-C Firmware Updates](usb_dfu.md) · [BLE Interface Spec](ble_interface_spec.md) · [Software Test Plan](test_plan.md) · [Contributing](../CONTRIBUTING.md)

> **Implementation Status Warning:** This document describes both the **currently implemented** architecture and the **target `v0.3` architecture** (marked **Implemented** vs. **Planned — Phase X**). `PumpService` (`SafetySupervisor`, `BasalScheduler`, `DeliveryLedger`), `Drv8426eDriver`, `Watchdog`, `PowerService`, `DfuService` (MCUboot + USB-C MCUmgr/DFU), `insubox_v0_3` board DTS, and HMI Safety UX are **Implemented** and unit-tested on `native_sim`; hardware-in-the-loop bring-up, gravimetric verification, and full BLE IDS remain **Pending `v0.3` PCB / Phase 3**.

---

## 1. Core Architectural Principles

1. **Symmetric `Service + IDevice` Layering** *(Implemented)*
   - Every domain is split into a **Service** (policy, state machine, `EventDispatcher` integration) and an **`IDevice` interface** (hardware driver or virtual/mock implementation selected via Kconfig or constructor injection).
   - Production code uses the Kconfig-selected device constructor; unit tests inject GMock/virtual devices directly.
2. **Peer-to-Peer `EventDispatcher` (No Central `Controller`)** *(Implemented)*
   - Services never call each other directly; all inter-service communication uses typed plain-struct events on `EventDispatcher` (`include/events/EventDispatcher.h`).
   - **Concurrency contract:** `dispatch()` is synchronous and non-blocking. Any service performing blocking I/O, UI rendering, or motor actuation offloads work to its own `k_work_q`.
   - **Memory contract:** Subscriptions occur during initialization only (no dynamic allocation after init). Listener capacity (`MAX_LISTENERS_PER_EVENT = 8`) and checked `subscribe()` returns are enforced across services.
3. **Two-Tier Defense in Depth for Insulin Delivery (IEC 62304 Class C Core)** *(Tier 1 Implemented; Tier 2 Partial)*
   - **Tier 1 — Inside `PumpService` (`SafetySupervisor` + `BasalScheduler` + `DeliveryLedger`, Implemented):** Acts as the single non-bypassable gatekeeper for all therapy requests (`BolusRequest`, `TempBasalRequest`, `BasalProfileUpdate`, `PrimeRequest`, `RetractRequest`, `StopBolus`), enforcing clinical and operational limits (max single bolus, max basal rate, max hourly delivery cap, primed/attached reservoir state, active mode mutex, clock-jump detection, USB-C wear-interlock policy) before invoking `IPumpDevice`. Full pharmacokinetic IOB modeling belongs in `AidService` (Phase 4).
   - **Tier 2 — Inside `IPumpDevice` (`InsuBoxDevice`, Partial — Phase 2):** Enforces physical and mechanical invariants (reservoir travel clamping, `DRV8428` `nFAULT` abort, N-sensor Devicetree `TMAG5273` support, and persisted gearbox axial end-play compensation are **Implemented**; `DRV8426E` PH/EN `nFAULT` latch before `nSLEEP = 0`, closed-loop occlusion detection, and stray magnetic field sanity checks are **Planned — Phase 2**).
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

![InsuBox target component architecture](diagrams/architecture.svg)

*Source: `doc/diagrams/architecture.puml`. After editing it, re-export the SVG with `plantuml -charset UTF-8 -tsvg doc/diagrams/architecture.puml` and commit both files.*

---

## 3. Subsystem Overview & Status

### `PumpService` & `IPumpDevice` (Class C)
- **`PumpService` (Safety Core Implemented):**
  - `SafetySupervisor` *(Implemented)*: Pure C++ policy gate with injectable clock (`IClock`) and configurable clinical limits.
  - `BasalScheduler` *(Implemented)*: 24 h basal profiles and TBR with deterministic midnight rollover and zero silent missed-tick catch-up boluses.
  - `DeliveryLedger` & `IStorage` / `NvsStorage` *(Implemented)*: NVS/Flash abstraction persisting confirmed delivered insulin, 2-bit `DRV8426E` electrical phase, safety limits, basal profiles, calibration LUT, plunger state, mid-bolus brownout reconciliation, and append-only delivery/alarm/fault ring log.
- **`InsuBoxDevice` + `Motor` + `PosSensor` (Implemented; HIL occlusion & stray-field checks Planned — Phase 2):**
  - `Drv8428Driver` + `Motor` *(Implemented)*: Stepper control with ramp timing, coil hold, and `nFAULT` abort (`rev_zero`).
  - `Drv8426eDriver` *(Implemented)*: PH/EN 2-bit Gray-code single-full-step sleep/wake (`0.00535 U/step` on `1:50` motor, `t_WAKE >= 1.2 ms`), phase persistence, and `nFAULT` IRQ (`P3.03`) latched/handled **before** asserting `nSLEEP = 0`.
  - `PosSensor` / `PosSensorMath` *(N-sensor 2/3-sensor DT support & end-play compensation Implemented; occlusion & stray-field detection Planned — Phase 2)*.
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
- `HmiService`, `InsuBoxHmiDevice` (`ST7789`/LVGL + buttons + `Buzzer`), `VirtualHmiDevice`, hold-to-confirm bolus, cancellable bolus with partial delivered amount, priority alarms, recovery menu, `Q2` display backlight sleep, and `native_sim` virtual framebuffer regression tests are **Implemented**.

### `ControlService` & `BLEComm` (Class B/C — Implemented; IDAS and Settings Planned, Phase 3)
- `BLEComm` and `ControlService` are **Implemented** with `CONFIG_BT_SMP_ENFORCE_MITM=y`.
- Phone pairing window, single bonded phone and bonded-only advertising are **Implemented** (see [Phone Access](ble_interface_spec.md#phone-access)).
- Bluetooth SIG **IDS** status and commands (bolus, temp basal, basal profile, stop/resume, alarms) and history export, **CTS**, **DIS** and **BAS** are **Implemented**.
- The history export reads `DeliveryLedger` through `PumpService`, up to 16 entries at a time (`RequestHistoryPage`, `HistoryPage`). Commands, basal and alarms run in between. `IdsHistoryCodec` turns the entries into IDS records; the pump stores nothing extra for it.
- Custom **IDAS** and **InsuBox Settings** services are **Planned — Phase 3** (see [BLE Interface Spec](ble_interface_spec.md)).

### `CgmService` & `AidService` (Class B — Planned, Phase 4)
- **`CgmService`:** Direct on-pump BLE Central connection to **Dexcom G7** (no G6 support) behind `ICgmDevice`, paired with `VirtualCgmDevice` for `native_sim` fault-injection tests.
- **`AidService`:** Pluggable `IAlgorithm` (starting from a simplified `oref0`/`oref1`-inspired baseline) issuing bounded temp-basal/micro-bolus requests exclusively through `PumpService::SafetySupervisor`.

### `ShellService` (Class A — Implemented, Dev/Bench Only)
- Provides interactive bench and calibration shell commands (`app/shell.conf`).
- Strictly compiled out of clinical/release builds (`CONFIG_IB_SHELL=n`), verified automatically in CI.

---

## 4. Build & Configuration Layers

| Config File | Purpose |
|---|---|
| `app/prj.conf` | Base configuration (BLE, SMP/MITM, NVS/settings, C++17, `CONFIG_IB_*` modules, `CONFIG_IB_SHELL=n` by default) |
| `app/hw_insubox.conf` | Hardware overlay enabling `InsuBoxDevice` pump, `PowerService`, & `ST7789`/LVGL HMI drivers |
| `app/hw_insubox_headless.conf` | Hardware overlay without display |
| `app/boards/insubox_v0_3_nrf54lm20a_cpuapp.conf` | `v0.3` app overlay enabling `DfuService`, MCUboot image manager, and on-demand USB HS CDC-ACM MCUmgr |
| `app/sysbuild.cmake` & `app/sysbuild/mcuboot_insubox_v0_3.conf` | `v0.3` MCUboot dual-slot ECDSA-P256 + USB DFU recovery configuration and dev-key build warning |
| `app/shell.conf` | Composable dev/bench overlay enabling `CONFIG_IB_SHELL=y` and motor shell commands |
| `app/boards/native_sim.conf` | `native_sim/native/64` overlay using virtual pump & HMI devices |
