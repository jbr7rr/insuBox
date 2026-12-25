# InsuBox Firmware Architecture

**Target RTOS / Language:** Vanilla Zephyr RTOS (`v4.5.0`), C++17 (no exceptions, no RTTI)  
**Related Docs:** [Roadmap](roadmap.md) · [BLE Interface Spec](ble_interface_spec.md) · [Software Test Plan](test_plan.md) · [Contributing](../CONTRIBUTING.md)

> **Implementation Status Warning:** This document describes both the **currently implemented** architecture and the **target `v0.3` architecture** (marked **Implemented** vs. **Planned — Phase X**). In particular, `PumpService::SafetySupervisor` is **not implemented yet** — today `PumpService` forwards `BolusRequest`, `PrimeRequest`, and `RetractRequest` directly to `IPumpDevice` with no clinical bolus, basal, or hourly limit enforcement beyond reservoir volume clamping.

---

## 1. Core Architectural Principles

1. **Symmetric `Service + IDevice` Layering** *(Implemented)*
   - Every domain is split into a **Service** (policy, state machine, `EventDispatcher` integration) and an **`IDevice` interface** (hardware driver or virtual/mock implementation selected via Kconfig or constructor injection).
   - Production code uses the Kconfig-selected device constructor; unit tests inject GMock/virtual devices directly.
2. **Peer-to-Peer `EventDispatcher` (No Central `Controller`)** *(Implemented; hardening Planned — Phase 1)*
   - Services never call each other directly; all inter-service communication uses typed plain-struct events on `EventDispatcher` (`include/events/EventDispatcher.h`).
   - **Concurrency contract:** `dispatch()` is synchronous and non-blocking. Any service performing blocking I/O, UI rendering, or motor actuation offloads work to its own `k_work_q`.
   - **Memory contract:** Subscriptions occur during initialization only (no dynamic allocation after init). Raising listener capacity and checking every `subscribe()` return value at startup are tracked in Phase 1.
3. **Two-Tier Defense in Depth for Insulin Delivery (IEC 62304 Class C Core)** *(Tier 1 Planned — Phase 2; Tier 2 Partial)*
   - **Tier 1 — Inside `PumpService` (`SafetySupervisor` + `BasalScheduler` + `DeliveryLedger`, Planned — Phase 2):** Will act as the single non-bypassable gatekeeper for all therapy requests (`BolusRequest`, `TempBasalRequest`, `BasalProfileUpdate`, `PrimeRequest`, `RetractRequest`, `StopDelivery`), enforcing clinical and operational limits (max single bolus, max basal rate, max hourly/IOB cap, primed/attached reservoir state, active mode mutex, USB-C wear-interlock policy) before invoking `IPumpDevice`. **Not enforced yet:** do not rely on `PumpService` for clinical dosing limits until Phase 2 lands.
   - **Tier 2 — Inside `IPumpDevice` (`InsuBoxDevice`, Partial — Phase 1/2):** Enforces physical and mechanical invariants (reservoir travel clamping and `DRV8428` `nFAULT` abort are **Implemented**; `DRV8426E` PH/EN `nFAULT` latch before `nSLEEP = 0`, closed-loop occlusion detection, stray magnetic field sanity checks, and gearbox axial end-play compensation are **Planned — Phase 1/2**).
   - Once Tier 1 is in place, because raw actuation commands never appear on `EventDispatcher`, upper services (`HmiService`, `ControlService`, `AidService`, `ShellService`) will not be able to bypass `SafetySupervisor`.
4. **Devicetree-Portable Hardware Strategy**
   - Application and device logic rely strictly on Zephyr APIs and Devicetree (no vendor-SDK calls in shared code).
   - **Board progression:**
     - `insubox_rev_zero` (`ESP32-S3`, `DRV8428`, 2× `TMAG5273`) — **Implemented** (interim bench rig; becomes legacy/best-effort once `v0.3` is brought up).
     - `insubox_v0_3` (`Fanstel BM20C` / `nRF54LM20A`, `DRV8426E` PH/EN single-full-step `0.00535 U/step` on `1:50` motor, 3× `TMAG5273` `x2` at `9.0 mm` pitch, `TPS3421` 2-button hardware reset, `ST7789` display `Q2` power gate, `BAT_MEAS` ADC, Power PCB with `USB_VBUS` detect, HS USB DFU, native Zephyr BLE light sleep) — **Planned — Phase 2** (board definition not yet added).
     - `native_sim/native/64` — **Implemented** (primary CI, unit-test, and simulation target).
   - Parameterizing `PosSensor` / `PosSensorMath` for **N collinear sensors (2 or 3)** via Devicetree is **Planned — Phase 1**.

---

## 2. System Component Diagram

@startuml
title InsuBox Target Component Architecture

package "Coordination Bus (Init-only subscriptions, non-blocking dispatch)" {
    [EventDispatcher] as ED
}

package "Safety-Critical Pump Core (IEC 62304 Class C)" {
    [PumpService\n(SafetySupervisor, BasalScheduler, DeliveryLedger — Phase 2)] as PS
    [IPumpDevice\nInsuBoxDevice | VirtualPumpDevice] as PD
    [Motor + IStepperDriver (DRV8428 / DRV8426E Ph2) + IStepTimer] as MTR
    [PosSensor + PosSensorMath\n(2x / 3x TMAG5273 via DT — N-sensor Ph1)] as POS
    [Hardware Watchdog & Safe-Boot Guard\n(Phase 2)] as WDT
}

package "Platform & Supporting Services" {
    [PowerService + IPowerDevice\n(BAT_MEAS, VBUS, PM Sleep — Phase 2)] as PWR
    [IStorage / HistoryLog\n(NVS Settings, Cal LUT, Ring Log — Phase 2)] as STO
    [BLEComm\n(Zephyr BLE Central + Peripheral)] as BLE
}

package "User, Companion & AID Services" {
    [HmiService + IHmiDevice\n(ST7789/LVGL + Buttons + Buzzer | Virtual/Mock)] as HMI
    [ControlService + IInsulinDeliveryDevice\n(BT SIG IDS/CTS/DIS/BAS + Custom — Phase 3)] as CTL
    [CgmService + ICgmDevice\n(Dexcom G7 Direct — Phase 4)] as CGM
    [AidService + IAlgorithm\n(Pluggable Loop — Phase 4)] as AID
    [ShellService\n(Dev / Bench Only — CONFIG_IB_SHELL=n in release)] as SHL
}

PS <--> ED
PWR <--> ED
HMI <--> ED
CTL <--> ED
CGM <--> ED
AID <--> ED
SHL <--> ED
BLE <--> ED

PS --> PD
PS --> STO
PD --> MTR
PD --> POS
PD --> STO
WDT ..> MTR
CTL --> BLE
CGM --> BLE
@enduml

---

## 3. Subsystem Overview & Status

### `PumpService` & `IPumpDevice` (Class C)
- **`PumpService` (Implemented pass-through; Safety Core Planned — Phase 2):**
  - `SafetySupervisor` *(Planned — Phase 2)*: Pure C++ policy gate with injectable clock and configurable clinical limits.
  - `BasalScheduler` *(Planned — Phase 2)*: 24 h basal profiles and TBR with deterministic midnight rollover and zero silent missed-tick catch-up boluses.
  - `DeliveryLedger` & `IStorage` *(Planned — Phase 2)*: NVS/Flash abstraction persisting confirmed delivered insulin, 2-bit `DRV8426E` electrical phase, safety limits, basal profiles, calibration LUT, plunger state, and append-only delivery/alarm/fault ring log.
- **`InsuBoxDevice` + `Motor` + `PosSensor` (Implemented on `rev_zero`; v0.3 extensions Planned — Phase 1/2):**
  - `Drv8428Driver` + `Motor` *(Implemented)*: Stepper control with ramp timing, coil hold, and `nFAULT` abort.
  - `Drv8426eDriver` *(Planned — Phase 2)*: PH/EN 2-bit Gray-code single-full-step sleep/wake (`0.00535 U/step` on `1:50` motor, `t_WAKE >= 1.2 ms`), phase persistence, and `nFAULT` IRQ latched/handled **before** asserting `nSLEEP = 0`.
  - `PosSensor` / `PosSensorMath` *(2-sensor soft-normalized LUT Implemented; 3-sensor DT support, end-play compensation, occlusion & stray-field detection Planned — Phase 1/2)*.
  - Hardware watchdog (`WDT`) *(Planned — Phase 2)*: Ensures stepper driver defaults to disabled (`nSLEEP = 0`) on MCU hang or unexpected reset.

### `PowerService` & `IPowerDevice` (Class B — Planned, Phase 2)
- Samples `BAT_MEAS` ADC with low/critical battery hysteresis alarms.
- Monitors USB-C `VBUS` attach/detach to drive the wear-interlock safety warning/policy.
- Coordinates display sleep (`Q2` backlight power gate + `ST7789` `SLPIN`) and `nRF54LM20A` Zephyr PM/BLE light sleep (target ≥ 3 days hard minimum, 5 days target on a single 18650 cell).

### `HmiService` & `IHmiDevice` (Class B — Implemented; Safety UX Planned, Phase 3)
- Basic `HmiService`, `InsuBoxHmiDevice` (`ST7789`/LVGL + buttons + `Buzzer`), and `VirtualHmiDevice` are **Implemented**.
- Deliberate safety UX (hold-to-confirm bolus, cancellable bolus displaying partial delivered amount, display sleep gating) and `native_sim` virtual framebuffer regression tests are **Planned — Phase 3**.

### `ControlService` & `BLEComm` (Class B/C — Skeleton Implemented; Full IDS Planned, Phase 3)
- `BLEComm`, `ControlService`, and initial `bt_ids`/`bt_cts` stubs are **Implemented** with `CONFIG_BT_SMP_ENFORCE_MITM=y`.
- Complete Bluetooth SIG **IDS** (Status, Status Changed, Annunciations, Features, Command Control Point, RACP/History Data), **BAS**, custom **IDAS**, and **InsuBox Settings** services are **Planned — Phase 3** (see [BLE Interface Spec](ble_interface_spec.md)).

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
| `app/hw_insubox.conf` | Hardware overlay enabling `InsuBoxDevice` pump & `ST7789`/LVGL HMI drivers |
| `app/hw_insubox_headless.conf` | Hardware overlay without display |
| `app/shell.conf` | Composable dev/bench overlay enabling `CONFIG_IB_SHELL=y` and motor shell commands |
| `app/boards/native_sim.conf` | `native_sim/native/64` overlay using virtual pump & HMI devices |
