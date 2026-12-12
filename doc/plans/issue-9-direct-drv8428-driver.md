# Plan: Direct GPIO + Counter + PWM DRV8428 Driver (Issue #9)

**Issue:** https://github.com/jbr7rr/insuBox/issues/9
**Status:** Approved

## Goal

Replace Zephyr's `ti,drv84xx` + `zephyr,gpio-step-dir-stepper-ctrl` stack in `Motor` with a direct DRV8428 driver (`gpio` + `pwm`) and a dedicated step timer (`counter`), behind clean mockable interfaces (`IStepperDriver` and `IStepTimer`).

This achieves:
- **Smooth ISR-level per-step acceleration ramp** with exact absolute-alarm step timing and zero workqueue jitter or cancellation races.
- **Clean hardware fault detection on `STEP_EN_FAULT` (`GPIO6`)** with strict IRQ-masking order so disabling `EN` (`GPIO7`) never causes spurious faults.
- **Independent `EN` and `nSLEEP` control** while preserving full Sleep mode between moves and `4 * microstep` indexer alignment.
- **Strict hardware/peripheral separation & reusable drivers**: `Drv8428Driver` and `CounterStepTimer` take their DT specs in their constructors (no hardcoded `DT_ALIAS` inside the drivers), and `insubox,drv8428.yaml` describes only DRV8428 IC resources.
- **Zero-overhead idiomatic C++ callbacks**: typed `IStepperDriverCallback` / `IStepTimerCallback` interfaces (matching `IMotorCallback` / `IPumpDeviceCallback`), with no `void *userData` casts and no `std::function` heap/type-erasure overhead in ISR paths.
- **No Zephyr `stepper` / `stepper_ctrl` API coupling** and simpler, deterministic unit tests without fake DT overlays.

---

## Hardware Reference (`pump_pcb_main_v0.2` + DRV8428 `SLOSE54C`)

Verified against `/home/jos/projects/pump/InsuBoxPump/pcb/pump_pcb_main_v0.2/pump_pcb_main/` and `/home/jos/projects/pump/Datasheets/drv8428.pdf`:

| Signal | ESP32-S3 Pin | DRV8428PWPR Pin | Electrical / Timing Notes |
| --- | --- | --- | --- |
| `STEP` | `GPIO2` (`&gpio0 2`) | Pin 13 (`STEP`) | Active-high rising-edge triggered; `t_WH(STEP) ≥ 970 ns`, `t_WL(STEP) ≥ 970 ns` (§6.6) |
| `STEP_DIR` | `GPIO43` (`&gpio1 11`) | Pin 14 (`DIR`) | `GPIO_ACTIVE_LOW` in board DTS; `t_SU(DIR) ≥ 200 ns`, `t_H(DIR) ≥ 200 ns` (§6.6) |
| `STEP_SLP` | `GPIO44` (`&gpio1 12`) | Pin 16 (`nSLEEP`) | `GPIO_ACTIVE_LOW`; low = Sleep mode (resets indexer to 45° home), high = awake (`t_WAKE = 1.2 ms`) |
| `STEP_EN` | `GPIO7` (`&gpio0 7`) | Pin 15 via `R1 = 1 kΩ` | `GPIO_ACTIVE_HIGH`; drives `EN/nFAULT` through `R1 = 1 kΩ` with `C3 = 10 nF` to GND (`τ = 10 µs < 20 µs` max per §7.3.7.1; H-bridge enable delay ~`100 µs`) |
| `STEP_EN_FAULT` | `GPIO6` (`&gpio0 6`) | Pin 15 (`EN/nFAULT`) | `GPIO_ACTIVE_LOW` input (no internal pull-up needed; pulled high by `GPIO7` via `R1` when enabled, pulled low by DRV8428 open-drain on UVLO/OCP/OTSD) |
| `STEP_M0` | `GPIO5` (`&gpio0 5`) | Pin 10 (`M0`) | Microstep mode select (Table 7-2: `0/0` = full step 100% current; tri-level supports `0`, `1`, Hi-Z) |
| `STEP_M1` | `GPIO3` (`&gpio0 3`) | Pin 12 (`M1`) | Microstep mode select (Table 7-2; quad-level supports `0`, `1`, Hi-Z) |
| `STEP_PWM` | `GPIO8` (`&mcpwm0` ch 0) | Pin 9 (`VREF`) | 100 kHz PWM into `R3 = 10 kΩ` / `R2 = 10 kΩ` / `C4 = 1 µF` (`R_eq = 5 kΩ`, `τ = 5 ms`, `5τ = 25 ms` settle); `I_FS = VREF / 3` |
| Step Timer | `timer0_counter` | — | ESP32-S3 GPTimer (`espressif,esp32-counter`, 40 MHz default clock = 25 ns/tick) |

---

## Architecture

### 1. Layering & Dependency Injection

Follow the project's existing two-constructor service DI pattern (`PumpService`, `HmiService`) and DTS-in-constructor driver pattern:

```
InsuBoxDevice
    └── Motor (IMotorCallback &, IStepperDriver &, IStepTimer &)
            │   implements IStepperDriverCallback, IStepTimerCallback
            ├── Step/ramp ISR state machine (pure integer math)
            ├── Unit <-> 4-step aligned step conversion
            ├── 25 ms VREF/driver settle & fault IRQ sequencing
            ├── Completion/fault k_work (NVS save, safe shutdown, callback)
            │
            ├── Production (DT specs + callbacks passed in constructors):
            │     ├── Drv8428Driver(DRV8428_DT_CONFIG_GET(DT_ALIAS(motor_drv)), *this)
            │     └── CounterStepTimer(DEVICE_DT_GET(DT_ALIAS(motor_timer)), *this)
            │
            └── Unit tests:
                  └── FakeStepperDriver + FakeStepTimer (zero DT overlay)
```

- `Motor` has **no** Zephyr `stepper`, `gpio`, `counter`, or `pwm` headers and no devicetree references in `Motor.h` / `Motor.cpp` (only the `CONFIG_IB_PUMP_INSUBOX_MOTOR_DRV8428`-guarded default wiring instantiates `Drv8428Driver` and `CounterStepTimer` with the board's DT aliases).
- `Motor(IMotorCallback &callback)` is enabled when `CONFIG_IB_PUMP_INSUBOX_MOTOR_DRV8428=y` and delegates to `Motor(callback, getDefaultDriver(*this), getDefaultTimer(*this))` (matching `PumpService` / `HmiService`).
- `Motor(IMotorCallback &callback, IStepperDriver &driver, IStepTimer &timer)` is always available when `CONFIG_IB_PUMP_INSUBOX_MOTOR=y`.
- `InsuBoxDevice` runs its state-machine work items (`bolusTask`, `retractTask`, `calSensorTask`, `primeTask`) and injects that same higher-priority dedicated `k_work_q` (`pump_workq`, default priority `-2` via `CONFIG_IB_PUMP_INSUBOX_WORKQ_PRIORITY`, above `k_sys_work_q` at `-1` and HMI at `0` while below BLE radio/HCI) into `Motor` for `mSettleWork` and `mCompletionWork`. It also exposes optional direct motor shell commands guarded by `CONFIG_IB_PUMP_INSUBOX_MOTOR_SHELL` (opt-in, `depends on IB_SHELL`, `default n`, enabled in `app/shell.conf` for development).

### 2. Custom Devicetree Binding (DRV8428 Only, No Extra Zephyr C Driver)

Add `dts/bindings/motor/insubox,drv8428.yaml` (auto-discovered via `dts_root: .` in `zephyr/module.yml`) containing **only** DRV8428 IC resources:
- `sleep-gpios`, `en-gpios`, `fault-gpios`, `m0-gpios`, `m1-gpios`, `step-gpios`, `dir-gpios`
- `pwms` (VREF PWM `&mcpwm0 0 10000 PWM_POLARITY_NORMAL`)

Update `boards/insubox/insubox_rev_zero/insubox_rev_zero_procpu.dts`:
- Replace `drv8428` (`ti,drv84xx`), `step_dir_ctrl` (`zephyr,gpio-step-dir-stepper-ctrl`), and `pwm_step_vref` with a single `drv8428` node (`compatible = "insubox,drv8428"`).
- Replace aliases `stepper`, `stepper-drv`, and `pwm-step-vref` with:
  - `motor-drv = &drv8428;`
  - `motor-timer = &timer0_counter;`
- Keep `pwm-buzzer` and `&timer0` / `timer0_counter` untouched.

### 3. Hardware & Callback Interfaces

#### `IStepperDriver` & `IStepperDriverCallback` (`include/pump/insubox/motor/IStepperDriver.h`)

```cpp
enum class MicrostepMode : uint16_t
{
    Full = 1,
    Half = 2,
    Quarter = 4,
    Eighth = 8,
    Sixteenth = 16,
    ThirtySecond = 32,
};

class IStepperDriverCallback
{
public:
    virtual ~IStepperDriverCallback() = default;
    virtual void onDriverFault() = 0;
};

class IStepperDriver
{
public:
    virtual ~IStepperDriver() = default;

    virtual int setMicrostep(MicrostepMode mode) = 0;
    virtual int setSleep(bool sleeping) = 0;
    virtual int setEnable(bool enabled) = 0;
    virtual int setVrefPwm(uint32_t periodNs, uint32_t pulseNs) = 0;
    virtual int setDirection(bool forward) = 0;

    // ISR-safe step pulse
    virtual int pulseStep() = 0;

    // Fault IRQ control
    virtual int enableFaultIrq() = 0;
    virtual int disableFaultIrq() = 0;
    virtual int isFaultActive(bool &faulted) const = 0;
};
```

#### `IStepTimer` & `IStepTimerCallback` (`include/pump/insubox/motor/IStepTimer.h`)

```cpp
class IStepTimerCallback
{
public:
    virtual ~IStepTimerCallback() = default;
    virtual void onStepTimerTick() = 0;
};

class IStepTimer
{
public:
    virtual ~IStepTimer() = default;

    // ISR-safe timing primitives
    virtual int start(uint32_t firstIntervalNs) = 0;
    virtual int scheduleNext(uint32_t intervalNs) = 0;
    virtual int stop() = 0;
};
```

Why typed callback interfaces instead of `void (*)(void *)` or `std::function`:
- Matches `IMotorCallback`, `IPumpDeviceCallback`, and `IHmiDeviceCallback` already used across the codebase.
- Zero heap allocation, zero `void *` casts, non-nullable reference registration, and single-instruction indirect dispatch (same cost as a function pointer in ISR).

### 4. Production Implementations (DTS Specs Passed in Constructors)

#### `Drv8428Driver` (`include/pump/insubox/motor/Drv8428Driver.h`, `lib/pump/insubox/motor/Drv8428Driver.cpp`)
- Accepts a `Drv8428Config` struct in its constructor, with a convenience `DRV8428_DT_CONFIG_GET(node_id)` macro populating all 7 `gpio_dt_spec`s and `pwm_dt_spec` from any `insubox,drv8428` DT node:
  ```cpp
  struct Drv8428Config
  {
      struct gpio_dt_spec sleepPin;
      struct gpio_dt_spec enPin;
      struct gpio_dt_spec faultPin;
      struct gpio_dt_spec m0Pin;
      struct gpio_dt_spec m1Pin;
      struct gpio_dt_spec stepPin;
      struct gpio_dt_spec dirPin;
      struct pwm_dt_spec vrefPwm;
  };

  class Drv8428Driver : public IStepperDriver
  {
  public:
      Drv8428Driver(const Drv8428Config &config, IStepperDriverCallback &callback);
      ...
  };
  ```
- **Constructor (`Drv8428Driver(const Drv8428Config &config, IStepperDriverCallback &callback)`)** (no `init()` or `setCallback()`):
  - Stores `IStepperDriverCallback &mCallback` as a non-nullable reference.
  - Verifies `device_is_ready` for every GPIO port and `pwm_is_ready_dt(&mConfig.vrefPwm)`, tracking `mReady` (methods return `-ENODEV` if not ready).
  - Configures outputs in safe idle state: `STEP` inactive, `DIR` inactive, `EN` inactive (`GPIO7` LOW), `nSLEEP` active (`GPIO44` active-low -> sleeping), `M0`/`M1` inactive, VREF PWM duty = 0.
  - Configures `GPIO6` (`faultPin`) as `GPIO_INPUT`, keeps interrupt disabled (`GPIO_INT_DISABLE` — so no IRQ can fire during `Motor` construction), registers `gpio_callback` trampoline invoking `mCallback.onDriverFault()`.
- **`setMicrostep(mode)`**:
  - Maps DRV8428 Table 7-2 (`0` = output low, `1` = output high, Hi-Z = `GPIO_DISCONNECTED`). Full step drives `M0 = 0`, `M1 = 0`.
- **`pulseStep()`** (called at top of step ISR):
  - `gpio_pin_set_dt(&mConfig.stepPin, 1)` → `k_busy_wait(2)` (>2× `t_WH(STEP) = 970 ns`) → `gpio_pin_set_dt(&mConfig.stepPin, 0)`.
- **Fault IRQ (`enableFaultIrq` / `disableFaultIrq` / `isFaultActive`)**:
  - `enableFaultIrq()`: `gpio_pin_interrupt_configure_dt(&mConfig.faultPin, GPIO_INT_LEVEL_ACTIVE)` (ISR masks IRQ immediately before returning).
  - `disableFaultIrq()`: `gpio_pin_interrupt_configure_dt(&mConfig.faultPin, GPIO_INT_DISABLE)`.
  - `isFaultActive(bool &faulted)`: `gpio_pin_get_dt(&mConfig.faultPin)` (`1` = fault active due to `GPIO_ACTIVE_LOW`).

#### `CounterStepTimer` (`include/pump/insubox/motor/CounterStepTimer.h`, `lib/pump/insubox/motor/CounterStepTimer.cpp`)
- Accepts `const struct device *counterDev` and `IStepTimerCallback &callback` in its constructor (`CounterStepTimer(DEVICE_DT_GET(DT_ALIAS(motor_timer)), *this)`).
- **Constructor (`CounterStepTimer(const struct device *counterDev, IStepTimerCallback &callback)`)** (no `init()` or `setCallback()`):
  - Stores `IStepTimerCallback &mCallback` as a non-nullable reference.
  - Verifies `mCounterDev != nullptr && device_is_ready(mCounterDev)`, tracking `mReady` (methods return `-ENODEV` if not ready).
  - Halts timer immediately (`counter_cancel_alarm` + `counter_stop` — ESP32 counter leaves timer running after init, so no tick IRQ can fire during `Motor` construction).
  - Caches `mTimerFreqHz = counter_get_freq(mCounterDev)` and configures guard period for late-alarm detection.
- **Absolute-alarm scheduling (`start` / `scheduleNext` / `stop`)**:
  - Converts `intervalNs` to counter ticks via `nsToTicks(intervalNs) = (uint64_t(intervalNs) * mTimerFreqHz) / 1'000'000'000ULL` (clamped to `>= 1`).
  - `start(firstIntervalNs)`: calls `counter_start`, reads current ticks `now`, sets `mNextAlarmTicks = now + nsToTicks(firstIntervalNs)`, and arms channel 0 with `COUNTER_ALARM_CFG_ABSOLUTE | COUNTER_ALARM_CFG_EXPIRE_WHEN_LATE`.
  - `scheduleNext(intervalNs)`: advances `mNextAlarmTicks += nsToTicks(intervalNs)` and re-arms with `COUNTER_ALARM_CFG_ABSOLUTE | COUNTER_ALARM_CFG_EXPIRE_WHEN_LATE`.
  - Thin `counter_alarm_callback_t` trampoline forwards directly to `mCallback.onStepTimerTick()`.
  - Why absolute alarms: rising-edge phase is locked to hardware timer ticks (25 ns resolution at 40 MHz), independent of the `2 µs` pulse hold, ramp math, or transient BLE IRQ latency.
  - `stop()`: calls `counter_cancel_alarm(mCounterDev, 0)` and `counter_stop(mCounterDev)`.

### 5. `Motor` State Machine, ISR Ramp & Sequencing

Files: `include/pump/insubox/motor/Motor.h`, `lib/pump/insubox/motor/Motor.cpp`

`Motor` privately (or protected) implements `IStepperDriverCallback` and `IStepTimerCallback`.

#### Enable / Disable Sequencing (Zero Spurious Faults, Non-Blocking Settle)
- **Phase 1 — Wake & Enable (`wakeAndEnableDriver` in caller thread)**:
  1. `setVref(powerPct)` (100 kHz PWM, `duty = powerPct * 0.30 / 100`)
  2. `mDriver.setDirection(deltaSteps > 0)`
  3. `mDriver.setSleep(false)` (release `nSLEEP` high)
  4. `mDriver.setEnable(true)` (drive `GPIO7` high; `EN/nFAULT` rises via `R1 = 1 kΩ`, `C3 = 10 nF`)
  5. Schedule `mSettleWork` (`k_work_delayable`) for `25 ms` (covers 25 ms VREF RC `5τ`, `1.2 ms` `t_WAKE`, `100 µs` H-bridge enable, `10 µs` `R1·C3`) while staying in `MotionState::Starting`, and return `0` immediately without blocking the caller or system workqueue.
- **Phase 2 — Post-Settle Arm & Start (`settleTask` after 25 ms)**:
  1. `mDriver.isFaultActive(faulted)` — if already faulted (e.g. UVLO/OTSD), transition to `Completing` (`Fault`) so `completionTask` shuts down the driver and notifies `onMotorCompleted(..., error = true)`.
  2. `mDriver.enableFaultIrq()`
  3. Re-check `mDriver.isFaultActive(faulted)` after arming the IRQ to close any edge-trigger race window.
  4. Transition `Starting → Moving` and call `mTimer.start(mFirstIntervalNs)`.
- **Disable (`disableDriver`)**:
  1. `mDriver.disableFaultIrq()` (**MUST happen before `EN` goes low**)
  2. `mDriver.setEnable(false)` (`GPIO7` low)
  3. `mDriver.setSleep(true)` (enter DRV8428 Sleep mode)
  4. `setVref(0)` (PWM duty = 0)

#### Per-Step Integer Acceleration Ramp (ISR-Safe, No FPU)
- ESP32-S3 (Xtensa LX7) forbids floating-point instructions in ISRs. All ISR ramp math uses pure `uint32_t` / `uint64_t` integer arithmetic.
- Parameters computed once in thread context before starting the timer:
  - `targetIntervalNs = INTERVAL_MIN + ((INTERVAL_MAX - INTERVAL_MIN) * (100 - speed)) / 100`
  - If `targetIntervalNs < RAMP_START_INTERVAL_NS` (`2 * INTERVAL_MIN = 1.5 ms`):
    - `startFreqMHz = 1'000'000'000'000ULL / RAMP_START_INTERVAL_NS` (milliHertz)
    - `targetFreqMHz = 1'000'000'000'000ULL / targetIntervalNs`
    - `maxFreqSpanMHz = (1'000'000'000'000ULL / INTERVAL_MIN) - startFreqMHz`
    - Scale `rampTotalSteps` proportionally to `(targetFreqMHz - startFreqMHz) / maxFreqSpanMHz` up to `RAMP_MAX_STEPS` (`160 * microstep`, ≈160 ms full ramp), minimum `1`.
  - Otherwise: no ramp (`rampTotalSteps = 0`), constant `targetIntervalNs`.
- On each ISR tick while `rampStepIndex < rampTotalSteps`:
  ```cpp
  rampStepIndex++;
  const uint32_t freqMHz = rampStartFreqMHz +
      static_cast<uint32_t>((static_cast<uint64_t>(rampTargetFreqMHz - rampStartFreqMHz) * rampStepIndex) / rampTotalSteps);
  const uint32_t nextIntervalNs = (rampStepIndex >= rampTotalSteps)
      ? targetIntervalNs
      : static_cast<uint32_t>(1000000000000ULL / freqMHz);
  ```
- Accel-only profile: stops cleanly on the final target step.

#### ISR / Thread Synchronization (`k_spinlock` + `k_work`)
- `MotionState`: `Idle`, `Starting`, `Moving`, `Completing`
- `CompletionReason`: `None`, `Completed`, `NoOp`, `Stopped`, `Fault`, `TimerError`
- All shared motion fields (`mState`, `mReason`, `mActualSteps`, `mPreMoveSteps`, `mRemainingSteps`, `mStepDir`, ramp counters) are synchronized with `struct k_spinlock mLock`.
- **`onStepTimerTick()` (ISR)**:
  1. Lock `mLock`; if `mState != Moving`, unlock and return.
  2. Call `mDriver.pulseStep()`.
  3. Update `mActualSteps += mStepDir`, decrement `mRemainingSteps`.
  4. If `mRemainingSteps == 0`: set `mState = Completing`, `mReason = Completed`, call `mTimer.stop()`, unlock, `k_work_submit(&mCompletionWork.work)`.
  5. Else: compute `nextIntervalNs`, call `mTimer.scheduleNext(nextIntervalNs)`. On error, set `mState = Completing`, `mReason = TimerError`, `mTimer.stop()`, unlock, `k_work_submit(&mCompletionWork.work)`.
- **`onDriverFault()` (ISR)**:
  1. Lock `mLock`; call `mTimer.stop()` and `mDriver.disableFaultIrq()`.
  2. If `mState == Starting`: set `mReason = Fault`, unlock (handled by `settleTask`).
  3. Else if `mState == Moving`: set `mState = Completing`, `mReason = Fault`, unlock, `k_work_submit(&mCompletionWork.work)`.
  4. Else: unlock (ignore if already completing/idle).
- **`stop()` (thread)**:
  1. Lock `mLock`; if `mState == Starting`: set `mReason = Stopped` and reschedule `mSettleWork` with `K_NO_WAIT` if already energized, unlock.
  2. Else if `mState == Moving`: call `mTimer.stop()`, set `mState = Completing`, `mReason = Stopped`, unlock, `k_work_submit(&mCompletionWork.work)`.
- **`completionTask()` (`k_work` on injected `mWorkQueue`, defaulting to `k_sys_work_q` in unit tests)**:
  1. Call `disableDriver()` (masks fault IRQ first, then `EN=0`, `nSLEEP=sleep`, `VREF=0`).
  2. Preserve `mActualSteps` across all completion reasons (including `Fault` and `TimerError`) so delivered insulin and plunger position remain a conservative upper bound for APS IOB and reservoir volume tracking.
  3. If `reason != NoOp && actualSteps != preMoveSteps`: compute `newPosition = static_cast<float>(actualSteps) / STEPS_PER_UNIT`, update `mCurrentPosition = newPosition`, and persist via `settings_save_one("ib/plPos", ...)`. (Zero-delta `NoOp` and zero-step aborts skip flash writes.)
  4. Transition `mState = Idle`, `mReason = None`.
  5. Invoke `mCallback.onMotorCompleted(delivered, newPosition, reason == Stopped, isError)`.
- **Zero-delta `moveToPosition`**:
  - If `targetSteps == mActualSteps`, submit `mCompletionWork` with `CompletionReason::NoOp` without energizing coils or writing NVS so callers like `InsuBoxDevice` always receive `onMotorCompleted`.
- **`~Motor()`**:
  - Stop timer, synchronously cancel `mSettleWork`, disable driver, and synchronously cancel `mCompletionWork` to guarantee no pending callback after destruction.
- **Coding standards compliance**:
  - Every function ≤ 60 lines, ≥ 2 explicit runtime `if` checks with error logging and return values, no dynamic allocation after init, bounded loops, `clang-format` formatted.

---

## Build & Kconfig Changes

1. **`lib/pump/insubox/Kconfig`**:
   - Under `IB_PUMP_INSUBOX`: select `IB_PUMP_INSUBOX_MOTOR` and `IB_PUMP_INSUBOX_MOTOR_DRV8428`; remove `imply STEPPER`, keep `imply PWM`, add `imply GPIO` and `imply COUNTER`.
   - Under `IB_PUMP_INSUBOX_MOTOR`: remove `imply STEPPER` and `imply PWM` so `Motor` compiles cleanly in unit tests without fake hardware drivers.
   - Add `IB_PUMP_INSUBOX_MOTOR_DRV8428`: enables `Drv8428Driver` + `CounterStepTimer` (implies `GPIO`, `COUNTER`, `PWM`).
2. **`lib/pump/CMakeLists.txt`**:
   - Keep `Motor.cpp` under `CONFIG_IB_PUMP_INSUBOX_MOTOR`.
   - Add `insubox/motor/Drv8428Driver.cpp` and `insubox/motor/CounterStepTimer.cpp` under `CONFIG_IB_PUMP_INSUBOX_MOTOR_DRV8428`.

---

## Test Plan

### Unit Tests (`tests/lib/pump/`)
- Remove `tests/lib/pump/app.overlay` and `tests/lib/pump/mocks/FakeMotorHardware.{h,cpp}`.
- Remove `CONFIG_PWM`, `CONFIG_PWM_FAKE`, `CONFIG_STEPPER`, `CONFIG_FAKE_STEPPER` from `tests/lib/pump/prj.conf` and remove `${ZEPHYR_BASE}/drivers/stepper` include from `tests/lib/pump/CMakeLists.txt`.
- Add `tests/lib/pump/mocks/FakeMotorHardware.h` providing `FakeStepperDriver` (`IStepperDriver`) and `FakeStepTimer` (`IStepTimer`) sharing an ordered event log (to assert exact call ordering, e.g. `disableFaultIrq` strictly before `setEnable(false)`), timestamps for 25 ms settle verification, PWM pulse history, and step interval history. Following `tst_HmiService.cpp`, tests invoke `static_cast<IStepTimerCallback &>(motor).onStepTimerTick()` and `static_cast<IStepperDriverCallback &>(motor).onDriverFault()` directly through small test helpers (checking timer-running / fault-IRQ-enabled state).
- Expand `tests/lib/pump/tst_Motor.cpp` to test:
  1. Constructor sets `MicrostepMode::Full`, leaves driver in safe idle state, and restores persisted NVS position.
  2. `setPosition` / `clearPosition` validation (NaN/Inf), 4-step alignment, and NVS persistence across reinstantiation.
  3. `deliver` / `moveToPosition` parameter validation, unset position (`-ENOENT`), busy rejection (`-EBUSY`), and 4-step indexer alignment without cumulative drift.
  4. Enable & settle sequence: `setVrefPwm` -> `setDirection` -> `setSleep(false)` -> `setEnable(true)` -> `≥ 25 ms` settle -> `isFaultActive` check -> `enableFaultIrq` -> `timer.start`.
  5. Pre-existing fault detected by `isFaultActive` after settle aborts move (`-EIO`) and shuts down driver safely.
  6. Low-speed move (`speed = 90`): constant interval, no ramp, exact step count, completion disables fault IRQ before `EN=0`, sleeps driver, sets VREF=0, saves NVS, notifies callback.
  7. High-speed move (`speed = 100`): smooth per-step strictly decreasing interval sequence from `1.5 ms` down to `0.75 ms`, settling flat at `0.75 ms` for remaining steps.
  8. Short high-speed move (`totalSteps < rampSteps`): terminates cleanly mid-ramp at exact step count.
  9. `stop()` mid-move and during `Starting`: halts timer/settle immediately, masks fault IRQ before `EN=0`, persists partial actual position (when moved), notifies `stopped = true, error = false`.
  10. `GPIO6` fault IRQ mid-move, during `Starting`, or in edge-race window: halts timer & masks fault IRQ immediately, preserves actual pulsed step count (and persists to NVS when moved), notifies partial `delivered` and updated `position` with `stopped = false, error = true` once; late step ticks ignored.
  11. Zero-delta `moveToPosition`: completes cleanly without stepping or writing NVS.
  12. Hardware error injection (`timer.start` / `timer.scheduleNext` failure): cleans up driver, masks fault IRQ, sets VREF=0.
  13. Destructor during active move safely stops timer, disables driver, and cancels pending completion work.

### Build & CI Verification
- Format check (`clang-format`) on all added/modified files.
- `west twister -T tests --integration --clobber-output`
- `west build -b insubox_rev_zero/esp32s3/procpu --sysbuild app -- -DOVERLAY_CONFIG="hw_insubox.conf"`
- `west build -d build_native -b native_sim/native/64 app -- -DOVERLAY_CONFIG="boards/native_sim.conf"`

### Hardware Verification Checklist (On `insubox_rev_zero`)
- [ ] Verify zero spurious fault interrupts across repeated `deliver`, `moveToPosition`, `stop`, and `retract` cycles.
- [ ] Verify real fault detection triggers cleanly (e.g. momentarily pulling `STEP_EN_FAULT` / `GPIO6` low during a move stops stepping and reports motor error).
- [ ] Check `STEP` pulse width (~2 µs) and per-step ramp spacing (smooth 1.5 ms → 0.75 ms ramp) with logic analyzer/oscilloscope if available.
- [ ] Run full `0 → 300 U` stroke dry and water-filled with `PosSensor` verification and zero skipped steps.
- [ ] Check ESP32-S3 stability if NVS/BLE flash writes occur while motor is idle (and verify no IRAM cache faults during stepping).

---

## File Summary

| Action | Path |
| --- | --- |
| Create | `dts/bindings/motor/insubox,drv8428.yaml` |
| Create | `include/pump/insubox/motor/IStepperDriver.h` |
| Create | `include/pump/insubox/motor/IStepTimer.h` |
| Create | `include/pump/insubox/motor/Drv8428Driver.h` |
| Create | `include/pump/insubox/motor/CounterStepTimer.h` |
| Create | `lib/pump/insubox/motor/Drv8428Driver.cpp` |
| Create | `lib/pump/insubox/motor/CounterStepTimer.cpp` |
| Modify | `boards/insubox/insubox_rev_zero/insubox_rev_zero_procpu.dts` |
| Modify | `include/pump/insubox/motor/Motor.h` |
| Modify | `lib/pump/insubox/motor/Motor.cpp` |
| Modify | `include/pump/insubox/InsuBoxDevice.h` |
| Modify | `lib/pump/insubox/InsuBoxDevice.cpp` |
| Create | `lib/pump/insubox/InsuBoxDeviceShell.cpp` |
| Modify | `lib/pump/insubox/CMakeLists.txt` |
| Modify | `lib/pump/insubox/Kconfig` |
| Modify | `app/shell.conf` |
| Modify | `lib/pump/CMakeLists.txt` |
| Delete | `tests/lib/pump/app.overlay` |
| Delete | `tests/lib/pump/mocks/FakeMotorHardware.cpp` |
| Modify | `tests/lib/pump/mocks/FakeMotorHardware.h` |
| Modify | `tests/lib/pump/CMakeLists.txt` |
| Modify | `tests/lib/pump/prj.conf` |
| Modify | `tests/lib/pump/tst_Motor.cpp` |
