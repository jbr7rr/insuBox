# InsuBox Firmware Architecture

**Target RTOS / Language:** Vanilla Zephyr RTOS (`v4.5.0`), C++17 (no exceptions, no RTTI)  
**Related Docs:** [Roadmap](roadmap.md) · [BLE Interface Spec](ble_interface_spec.md) · [Software Test Plan](test_plan.md) · [Contributing](../CONTRIBUTING.md)

---

## 1. Core Architectural Principles

1. **Symmetric `Service + IDevice` Layering**
   - Every domain is split into a **Service** (policy, state machine, safety gating, `EventDispatcher` integration) and an **`IDevice` interface** (hardware driver or virtual/mock implementation selected via Kconfig or constructor injection).
   - Production code uses the Kconfig-selected device constructor; unit tests inject GMock/virtual devices directly.
2. **Peer-to-Peer `EventDispatcher` (No Central `Controller`)**
   - Services never call each other directly; all inter-service communication uses typed plain-struct events on `EventDispatcher` (`include/events/EventDispatcher.h`).
   - **Concurrency contract:** `dispatch()` is synchronous and non-blocking. Any service performing blocking I/O, UI rendering, or motor actuation offloads work to its own `k_work_q`.
   - **Memory contract:** Subscriptions occur during initialization only (no dynamic allocation after init). Listener limits are sized with margin and checked at startup.
3. **Two-Tier Defense in Depth for Insulin Delivery (IEC 62304 Class C Core)**
   - **Tier 1 — Inside `PumpService` (`SafetySupervisor` + `BasalScheduler` + `DeliveryLedger`):** Single non-bypassable gatekeeper for all therapy requests (`BolusRequest`, `TempBasalRequest`, `BasalProfileUpdate`, `PrimeRequest`, `RetractRequest`, `StopDelivery`). Enforces clinical and operational limits (max single bolus, max basal rate, max hourly/IOB cap, primed/attached reservoir state, active mode mutex, USB-C wear-interlock policy) before invoking `IPumpDevice`.
   - **Tier 2 — Inside `IPumpDevice` (`InsuBoxDevice`):** Enforces physical and mechanical invariants (reservoir travel limits, per-move step cap, `DRV8426E` `nFAULT` immediate abort latched before `nSLEEP = 0`, closed-loop `TMAG5273` Hall-vs-step discrepancy / occlusion detection, stray magnetic field sanity checks, gearbox axial end-play compensation).
   - Because raw actuation commands never appear on `EventDispatcher`, upper services (`HmiService`, `ControlService`, `AidService`, `ShellService`) cannot bypass `SafetySupervisor`.
4. **Devicetree-Portable Hardware Strategy**
   - Application and device logic rely strictly on Zephyr APIs and Devicetree (no vendor-SDK calls in shared code).
   - **Board progression:**
     - `insubox_rev_zero` (`ESP32-S3`, `DRV8428`, 2× `TMAG5273`): interim bench rig (legacy/best-effort once `v0.3` is brought up).
     - `insubox_v0_3` (`Fanstel BM20C` / `nRF54LM20A`, `DRV8426E` PH/EN single-full-step `0.00535 U/step` on `1:50` motor, 3× `TMAG5273` `x2` at `9.0 mm` pitch, `TPS3421` 2-button hardware reset, `ST7789` display `Q2` power gate, `BAT_MEAS` ADC, Power PCB with `USB_VBUS` detect, HS USB DFU, native Zephyr BLE light sleep): primary target hardware.
     - `native_sim/native/64`: primary CI, unit-test, and HMI simulation target.
   - `PosSensor` / `PosSensorMath` are parameterized for **N collinear sensors (2 or 3)** via Devicetree so `rev_zero` and `v0.3` share the same tested math.

---

## 2. System Component Diagram

```mermaid
flowchart TB
    subgraph Bus["Coordination Bus (Init-only subscriptions, non-blocking dispatch)"]
        ED["EventDispatcher"]
    end

    subgraph Core["Safety-Critical Pump Core (IEC 62304 Class C)"]
        PS["PumpService\n(SafetySupervisor, BasalScheduler, DeliveryLedger)"]
        PD["IPumpDevice\nInsuBoxDevice | VirtualPumpDevice"]
        MTR["Motor + IStepperDriver (DRV8426E / DRV8428) + IStepTimer"]
        POS["PosSensor + PosSensorMath\n(N x TMAG5273 via DT)"]
        WDT["Hardware Watchdog & Safe-Boot Guard"]
    end

    subgraph Platform["Platform & Supporting Services"]
        PWR["PowerService + IPowerDevice\n(BAT_MEAS ADC, Charger/VBUS, PM Sleep)"]
        STO["IStorage / HistoryLog\n(NVS Settings, Cal LUT, Delivery & Fault Ring Log)"]
        BLE["BLEComm (Zephyr BLE Central + Peripheral)"]
    end

    subgraph Upper["User, Companion & AID Services"]
        HMI["HmiService + IHmiDevice\n(ST7789/LVGL + Buttons + Buzzer | Virtual/Mock)"]
        CTL["ControlService + IInsulinDeliveryDevice\n(BT SIG IDS, CTS, DIS, BAS + Custom AID/Settings)"]
        CGM["CgmService + ICgmDevice\n(Dexcom G7 Direct | VirtualCgmDevice)"]
        AID["AidService + IAlgorithm\n(Pluggable Loop Algorithm — Phase 4)"]
        SHL["ShellService\n(Dev / Bench Builds Only — CONFIG_IB_SHELL=n in release)"]
    end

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
    WDT -.-> MTR
    CTL --> BLE
    CGM --> BLE
```

---

## 3. Subsystem Overview

### `PumpService` & `IPumpDevice` (Class C)
- **`SafetySupervisor`:** Pure C++ policy gate with injectable clock and configurable clinical limits; rejects unsafe, unprimed, concurrent, or USB-interlocked delivery requests.
- **`BasalScheduler`:** Executes 24 h basal profiles and temporary basal rates (TBR) with deterministic midnight rollover and zero silent missed-tick catch-up boluses after reboot or clock jump.
- **`DeliveryLedger` & `IStorage`:** Abstracts NVS/Flash behind an injectable interface (in-memory fake for `native_sim`). Persists confirmed delivered insulin, 2-bit `DRV8426E` electrical phase, safety limits, basal profiles, `TMAG5273` calibration LUT, last confirmed plunger state (brownout recovery), and an append-only ring log of deliveries, alarms, and faults.
- **`InsuBoxDevice` + `Motor` + `PosSensor`:**
  - `Drv8426eDriver` (v0.3): PH/EN 2-bit Gray-code single-full-step sleep/wake (`0.00535 U/step` on `1:50` motor, `t_WAKE >= 1.2 ms`), persists electrical phase, and latches/handles `nFAULT` IRQ **before** asserting `nSLEEP = 0` so OCP/OTSD/UVLO faults are never silently cleared.
  - `PosSensor` / `PosSensorMath`: Scale-invariant, angle-weighted LUT matching across N collinear `TMAG5273` sensors, gearbox axial end-play compensation, closed-loop step-vs-Hall occlusion detection, and stray magnetic field anomaly detection.
  - Hardware watchdog (`WDT`) ensures stepper driver defaults to disabled (`nSLEEP = 0`) on MCU hang or unexpected reset.

### `PowerService` & `IPowerDevice` (Class B)
- Samples `BAT_MEAS` ADC with low/critical battery hysteresis alarms.
- Monitors USB-C `VBUS` attach/detach to drive the wear-interlock safety warning/policy.
- Coordinates display sleep (`Q2` backlight power gate + `ST7789` `SLPIN`) and `nRF54LM20A` Zephyr PM/BLE light sleep (target ≥ 3 days hard minimum, 5 days target on a single 18650 cell).

### `HmiService` & `IHmiDevice` (Class B)
- Handles deliberate safety UX on physical buttons and `ST7789`/LVGL display (hold-to-confirm bolus, immediately cancellable bolus displaying partial delivered amount, BLE MITM passkey confirmation, clear visual + audible `Buzzer` alarms).
- Tested on `native_sim` via `MockHmiDevice` behavioral unit tests and virtual framebuffer layout regression checks.

### `ControlService` & `BLEComm` (Class B/C)
- Implements Bluetooth SIG **IDS** (Status, Status Changed, Annunciations, Features, Command Control Point, RACP/History Data), **CTS**, **DIS**, and **BAS**, plus custom **IDAS** and **InsuBox Settings** services (see [BLE Interface Spec](ble_interface_spec.md)).
- Enforces BLE LE Secure Connections with mandatory MITM numeric passkey confirmation and bonded-only therapy control.

### `CgmService` & `AidService` (Phase 4 — Class B)
- **`CgmService`:** Direct on-pump BLE Central connection to **Dexcom G7** (no G6 support) behind `ICgmDevice`, paired with `VirtualCgmDevice` for `native_sim` fault-injection tests.
- **`AidService`:** Pluggable `IAlgorithm` (starting from a simplified `oref0`/`oref1`-inspired baseline) issuing bounded temp-basal/micro-bolus requests exclusively through `PumpService::SafetySupervisor`.

### `ShellService` (Class A — Dev/Bench Only)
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
