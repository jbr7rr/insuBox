#include <pump/insubox/motor/Motor.h>

#ifdef CONFIG_IB_PUMP_INSUBOX_MOTOR_DRV8428
#include "CounterStepTimer.h"
#include "Drv8428Driver.h"
#elif defined(CONFIG_IB_PUMP_INSUBOX_MOTOR_DRV8426E)
#include "CounterStepTimer.h"
#include "Drv8426eDriver.h"
#endif

#include <cmath>
#include <cstring>
#include <errno.h>

#define LOG_LEVEL LOG_LEVEL_DBG
#include <zephyr/logging/log.h>
#include <zephyr/sys/crc.h>

LOG_MODULE_REGISTER(ib_motor);

namespace
{
    // Motor settings, for motor: m3, ratio 1:298
    constexpr MicrostepMode STEPPER_MICRO_STEP = MicrostepMode::Full;
    constexpr uint32_t MICRO_STEP_VALUE = microstepDivisor(STEPPER_MICRO_STEP);
    static_assert(MICRO_STEP_VALUE > 0U, "Microstep value must be positive");

#ifdef CONFIG_IB_PUMP_INSUBOX_MOTOR_M3_1_298
    constexpr uint32_t INTERVAL_MAX_NS = 15000000U / MICRO_STEP_VALUE;
    constexpr uint32_t INTERVAL_MIN_NS = 750000U / MICRO_STEP_VALUE;
    constexpr uint32_t RAMP_START_INTERVAL_NS = 4U * INTERVAL_MIN_NS;
    constexpr int32_t FULL_STEPS_PER_UNIT = 1090;
    constexpr int32_t STEPS_PER_UNIT = static_cast<int32_t>(MICRO_STEP_VALUE) * FULL_STEPS_PER_UNIT;
    constexpr bool INVERT_DIRECTION = false;
#elif defined(CONFIG_IB_PUMP_INSUBOX_MOTOR_M3_1_50)
    // 1:50 gearbox config (same GM12-15BY stepper rotor, ~6x faster linear travel,
    // opposite output shaft rotation relative to 1:298 due to gearbox stage parity).
    // Start ramp from 20 Hz (50 ms) to avoid startup slip under 6x higher reflected plunger load;
    // RAMP_MAX_STEPS (160 full steps) is intentionally shared with 1:298 (verified loaded to 40% power at speed 100).
    // Note: 4-full-step indexer cycle quantization at 187 full steps/U gives ~0.0214 U per step (+/-0.0107 U rounding),
    // so requests below ~0.0107 U quantize to 0 steps and return -EINVAL.
    constexpr uint32_t INTERVAL_MAX_NS = 90000000U / MICRO_STEP_VALUE;
    constexpr uint32_t INTERVAL_MIN_NS = 750000U / MICRO_STEP_VALUE;
    constexpr uint32_t RAMP_START_INTERVAL_NS = 50000000U / MICRO_STEP_VALUE;
    constexpr int32_t FULL_STEPS_PER_UNIT = 187;
    constexpr int32_t STEPS_PER_UNIT = static_cast<int32_t>(MICRO_STEP_VALUE) * FULL_STEPS_PER_UNIT;
    constexpr bool INVERT_DIRECTION = true;
#else
#error "No motor configuration selected"
#endif

    constexpr uint32_t RAMP_MAX_STEPS = 160U * MICRO_STEP_VALUE;
    constexpr uint64_t MILLIHERTZ_PER_NS_NUMERATOR = 1000000000000ULL;

    // 100 kHz VREF PWM; rated duty per-mille is queried from the active IStepperDriver
    // (410 per-mille / 41.0% on DRV8428, 459 per-mille / 45.9% on DRV8426E for 160 mA/phase).
    constexpr uint32_t VREF_PWM_PERIOD_NS = 10000U;
    constexpr uint8_t MAX_SPEED = 100U;
    constexpr uint8_t MAX_POWER_PCT = 150U;

    // Conservative per-move step cap (full reservoir + 20 U homing margin) to bound any single
    // hardware move even if an upstream caller passes a corrupted or runaway target.
#ifdef CONFIG_IB_PUMP_RESERVOIR_VOLUME
    constexpr uint32_t MAX_MOVE_UNITS = static_cast<uint32_t>(CONFIG_IB_PUMP_RESERVOIR_VOLUME) + 20U;
#else
    constexpr uint32_t MAX_MOVE_UNITS = 320U;
#endif
    constexpr uint32_t MAX_STEPS_PER_MOVE = MAX_MOVE_UNITS * static_cast<uint32_t>(STEPS_PER_UNIT);

    // VREF RC filter: R_eq = 5 kOhm, C = 1 uF -> tau = 5 ms, 5*tau = 25 ms.
    // Also covers DRV8428/DRV8426E t_WAKE (1.2 ms), H-bridge enable (~100 us), and EN/nFAULT RC (10 us).
    constexpr int DRIVER_SETTLE_TIME_MS = 25;

    static_assert(INTERVAL_MAX_NS > INTERVAL_MIN_NS, "INTERVAL_MAX_NS must exceed INTERVAL_MIN_NS");

    bool unitsToAlignedStepsChecked(float units, uint32_t alignment, int64_t &outSteps)
    {
        if (!std::isfinite(units))
        {
            return false;
        }
        const uint32_t safeAlignment = (alignment > 0U) ? alignment : 1U;
        const int64_t cycleSteps = static_cast<int64_t>(safeAlignment) * static_cast<int64_t>(MICRO_STEP_VALUE);
        const double rawSteps = static_cast<double>(units) * static_cast<double>(STEPS_PER_UNIT);
        // Reject values that cannot safely convert to int64_t or exceed +/- 2x MAX_STEPS_PER_MOVE
        // before rounding, preventing int32_t/int64_t wraparound from bypassing the step cap.
        constexpr double MAX_REPRESENTABLE_STEPS = static_cast<double>(MAX_STEPS_PER_MOVE) * 2.0;
        if (std::fabs(rawSteps) > MAX_REPRESENTABLE_STEPS)
        {
            return false;
        }
        const double rawCycles = rawSteps / static_cast<double>(cycleSteps);
        outSteps = static_cast<int64_t>(std::llround(rawCycles)) * cycleSteps;
        return true;
    }

    constexpr char SETTINGS_SUB_KEY[] = "ib";
    constexpr char SETTINGS_PLUNGER_POS_KEY[] = "plPos";
    constexpr char SETTINGS_PLUNGER_POS_FULL_KEY[] = "ib/plPos";

    struct StoredPosition
    {
        float position;
        uint32_t crc;
    };

    uint32_t positionCrc(float position)
    {
        return crc32_ieee(reinterpret_cast<const uint8_t *>(&position), sizeof(position));
    }

    void savePlungerPosition(float position)
    {
        if (!std::isfinite(position))
        {
            LOG_ERR("Refusing to persist non-finite plunger position");
            return;
        }
        const StoredPosition stored{position, positionCrc(position)};
        const int saveErr = settings_save_one(SETTINGS_PLUNGER_POS_FULL_KEY, &stored, sizeof(stored));
        if (saveErr < 0)
        {
            LOG_ERR("Failed to save plunger position to settings: %d", saveErr);
        }
    }
} // namespace

#ifdef CONFIG_IB_PUMP_INSUBOX_MOTOR_HAS_HW_BACKEND
Motor::Motor(IMotorCallback &callback, struct k_work_q &workQueue)
    : Motor(callback, getDefaultDriver(*this), getDefaultTimer(*this), workQueue)
{
}

IStepperDriver &Motor::getDefaultDriver(Motor &motor)
{
#ifdef CONFIG_IB_PUMP_INSUBOX_MOTOR_DRV8426E
    static Drv8426eDriver instance{DRV8426E_DT_CONFIG_GET(DT_ALIAS(motor_drv)),
                                   [](void *ctx) { static_cast<Motor *>(ctx)->onDriverFault(); }, &motor};
#else
    static Drv8428Driver instance{DRV8428_DT_CONFIG_GET(DT_ALIAS(motor_drv)),
                                  [](void *ctx) { static_cast<Motor *>(ctx)->onDriverFault(); }, &motor};
#endif
    return instance;
}

IStepTimer &Motor::getDefaultTimer(Motor &motor)
{
    static CounterStepTimer instance{DEVICE_DT_GET(DT_ALIAS(motor_timer)),
                                     [](void *ctx) { static_cast<Motor *>(ctx)->onStepTimerTick(); }, &motor};
    return instance;
}
#endif

Motor::Motor(IMotorCallback &callback, IStepperDriver &driver, IStepTimer &timer, struct k_work_q &workQueue)
    : mCallback(callback), mDriver(driver), mTimer(timer), mWorkQueue(workQueue)
{
    initWorkItems();

    const int microstepErr = mDriver.setMicrostep(STEPPER_MICRO_STEP);
    if (microstepErr != 0)
    {
        LOG_ERR("Failed to configure microstep resolution: %d", microstepErr);
    }

    const int subsysErr = settings_subsys_init();
    if (subsysErr != 0)
    {
        LOG_ERR("Failed to initialize settings subsystem: %d", subsysErr);
        return;
    }

    const int loadErr = settings_load_subtree_direct(
        SETTINGS_SUB_KEY,
        [](const char *key, size_t len, settings_read_cb readCb, void *cbArg, void *param) {
            if (param == nullptr)
            {
                return -EINVAL;
            }
            return static_cast<Motor *>(param)->loadCb(key, len, readCb, cbArg);
        },
        this);
    if (loadErr != 0)
    {
        LOG_WRN("Failed to load motor settings subtree: %d", loadErr);
    }
}

void Motor::initWorkItems()
{
    mSettleWork.motor = this;
    k_work_init_delayable(&mSettleWork.work, [](struct k_work *work) {
        if (work == nullptr)
        {
            return;
        }
        SettleWork *settleWork = CONTAINER_OF(k_work_delayable_from_work(work), SettleWork, work);
        if (settleWork->motor != nullptr)
        {
            settleWork->motor->settleTask();
        }
    });

    mCompletionWork.motor = this;
    k_work_init_delayable(&mCompletionWork.work, [](struct k_work *work) {
        if (work == nullptr)
        {
            return;
        }
        CompletionWork *completionWork = CONTAINER_OF(k_work_delayable_from_work(work), CompletionWork, work);
        if (completionWork->motor != nullptr)
        {
            completionWork->motor->completionTask();
        }
    });
}

Motor::~Motor()
{
    k_spinlock_key_t key = k_spin_lock(&mLock);
    const int stopErr = mTimer.stop();
    const bool shouldDisable = mDriverEnergized;
    mDriverEnergized = false;
    mRemainingSteps = 0U;
    mState = MotionState::Idle;
    mReason = CompletionReason::None;
    k_spin_unlock(&mLock, key);

    struct k_work_sync settleSync = {};
    (void)k_work_cancel_delayable_sync(&mSettleWork.work, &settleSync);

    if (stopErr != 0)
    {
        LOG_WRN("Failed to stop step timer during destruction: %d", stopErr);
    }

    if (shouldDisable)
    {
        disableDriver();
    }

    struct k_work_sync completionSync = {};
    (void)k_work_cancel_delayable_sync(&mCompletionWork.work, &completionSync);
}

int Motor::deliver(float units, uint8_t speed, uint8_t powerPct)
{
    if (!std::isfinite(units) || units <= 0.0f)
    {
        LOG_ERR("Invalid delivery units: %.4f", static_cast<double>(units));
        return -EINVAL;
    }

    int64_t steps = 0;
    if (!unitsToAlignedStepsChecked(units, mDriver.stepAlignment(), steps))
    {
        LOG_ERR("Delivery units %.4f exceed representable step range", static_cast<double>(units));
        return -ERANGE;
    }
    if (steps <= 0)
    {
        LOG_ERR("Delivery units %.4f quantize to zero steps", static_cast<double>(units));
        return -EINVAL;
    }

    LOG_INF("Delivering %.2f units (%lld steps) at speed %u with power %u%%", static_cast<double>(units),
            static_cast<long long>(steps), speed, powerPct);
    return startMove(steps, false, speed, powerPct);
}

int Motor::moveToPosition(float units, uint8_t speed, uint8_t powerPct)
{
    if (!std::isfinite(units))
    {
        LOG_ERR("Invalid target position");
        return -EINVAL;
    }

    int64_t steps = 0;
    if (!unitsToAlignedStepsChecked(units, mDriver.stepAlignment(), steps))
    {
        LOG_ERR("Target position %.4f exceeds representable step range", static_cast<double>(units));
        return -ERANGE;
    }

    return startMove(steps, true, speed, powerPct);
}

void Motor::stop()
{
    LOG_INF("Stopping motor");

    k_spinlock_key_t key = k_spin_lock(&mLock);
    if (mState == MotionState::Starting)
    {
        mReason = CompletionReason::Stopped;
        if (mDriverEnergized)
        {
            (void)k_work_reschedule_for_queue(&mWorkQueue, &mSettleWork.work, K_NO_WAIT);
        }
        k_spin_unlock(&mLock, key);
        return;
    }

    if (mState != MotionState::Moving)
    {
        k_spin_unlock(&mLock, key);
        return;
    }

    const int stopErr = mTimer.stop();
    mState = MotionState::Completing;
    mReason = CompletionReason::Stopped;
    k_spin_unlock(&mLock, key);

    if (stopErr != 0)
    {
        LOG_ERR("Failed to stop step timer: %d", stopErr);
    }

    (void)submitCompletionWork();
}

int Motor::setPosition(float position)
{
    if (!std::isfinite(position))
    {
        LOG_ERR("Invalid position value");
        return -EINVAL;
    }

    int64_t alignedSteps64 = 0;
    if (!unitsToAlignedStepsChecked(position, mDriver.stepAlignment(), alignedSteps64))
    {
        LOG_ERR("Position %.4f exceeds representable step range", static_cast<double>(position));
        return -ERANGE;
    }
    const int32_t alignedSteps = static_cast<int32_t>(alignedSteps64);
    const float alignedPosition = static_cast<float>(alignedSteps) / STEPS_PER_UNIT;
    LOG_INF("Setting position to %.2f (aligned %.4f, %d steps)", static_cast<double>(position),
            static_cast<double>(alignedPosition), alignedSteps);

    k_spinlock_key_t key = k_spin_lock(&mLock);
    if (mState != MotionState::Idle)
    {
        k_spin_unlock(&mLock, key);
        LOG_ERR("Cannot set position while motor is active");
        return -EBUSY;
    }
    mActualSteps = alignedSteps;
    mCurrentPosition = alignedPosition;
    k_spin_unlock(&mLock, key);

    savePlungerPosition(alignedPosition);
    return 0;
}

void Motor::clearPosition()
{
    k_spinlock_key_t key = k_spin_lock(&mLock);
    if (mState != MotionState::Idle)
    {
        k_spin_unlock(&mLock, key);
        LOG_ERR("Cannot clear position while motor is active");
        return;
    }
    mCurrentPosition = std::nullopt;
    mActualSteps = 0;
    k_spin_unlock(&mLock, key);

    const int delErr = settings_delete(SETTINGS_PLUNGER_POS_FULL_KEY);
    if (delErr != 0 && delErr != -ENOENT)
    {
        LOG_ERR("Failed to delete plunger position from settings: %d", delErr);
    }
}

std::optional<float> Motor::getPosition() const
{
    k_spinlock_key_t key = k_spin_lock(&mLock);
    const std::optional<float> position = mCurrentPosition;
    k_spin_unlock(&mLock, key);
    return position;
}

int64_t Motor::unitsToAlignedSteps(float units) const
{
    int64_t steps = 0;
    if (!unitsToAlignedStepsChecked(units, mDriver.stepAlignment(), steps))
    {
        return 0;
    }
    return steps;
}

bool Motor::quantizesToZeroSteps(float units) const
{
    int64_t steps = 0;
    if (!unitsToAlignedStepsChecked(units, mDriver.stepAlignment(), steps))
    {
        return false;
    }
    return steps == 0;
}

float Motor::floorAlignedUnits(float units) const
{
    if (!std::isfinite(units) || units <= 0.0f)
    {
        return 0.0f;
    }
    const int64_t alignment = std::max<int64_t>(1, mDriver.stepAlignment());
    const int64_t rawSteps = static_cast<int64_t>(std::floor(static_cast<double>(units) * STEPS_PER_UNIT));
    const int64_t alignedSteps = (rawSteps / alignment) * alignment;
    return static_cast<float>(static_cast<double>(alignedSteps) / STEPS_PER_UNIT);
}

int Motor::startMove(int64_t steps, bool absolute, uint8_t speed, uint8_t powerPct)
{
    if (speed == 0U || speed > MAX_SPEED || powerPct == 0U || powerPct > MAX_POWER_PCT)
    {
        LOG_ERR("Invalid input params: speed %u, powerPct %u", speed, powerPct);
        return -EINVAL;
    }

    k_spinlock_key_t key = k_spin_lock(&mLock);
    if (!mCurrentPosition.has_value())
    {
        k_spin_unlock(&mLock, key);
        LOG_ERR("Current position is not set");
        return -ENOENT;
    }
    if (mState != MotionState::Idle)
    {
        k_spin_unlock(&mLock, key);
        LOG_ERR("Motor is busy");
        return -EBUSY;
    }

    const int64_t deltaSteps = absolute ? (steps - static_cast<int64_t>(mActualSteps)) : steps;
    if (deltaSteps == 0)
    {
        if (!absolute)
        {
            k_spin_unlock(&mLock, key);
            LOG_ERR("Zero step move requested");
            return -EINVAL;
        }
        mPreMoveSteps = mActualSteps;
        mRemainingSteps = 0U;
        mDriverEnergized = false;
        mState = MotionState::Completing;
        mReason = CompletionReason::Completed;
        k_spin_unlock(&mLock, key);
        return submitCompletionWork();
    }

    const bool forward = (deltaSteps > 0);
    const uint64_t stepMagnitude = forward ? static_cast<uint64_t>(deltaSteps) : static_cast<uint64_t>(-deltaSteps);
    if (stepMagnitude > static_cast<uint64_t>(MAX_STEPS_PER_MOVE))
    {
        k_spin_unlock(&mLock, key);
        LOG_ERR("Requested move (%llu steps) exceeds per-move safety cap (%u steps)",
                static_cast<unsigned long long>(stepMagnitude), MAX_STEPS_PER_MOVE);
        return -ERANGE;
    }
    mPreMoveSteps = mActualSteps;
    mStepDir = forward ? 1 : -1;
    mRemainingSteps = static_cast<uint32_t>(stepMagnitude);
    mDriverEnergized = false;
    mState = MotionState::Starting;
    mReason = CompletionReason::None;
    k_spin_unlock(&mLock, key);

    mFirstIntervalNs = computeInitialIntervalAndRamp(speed);
    const int wakeErr = wakeAndEnableDriver(forward, powerPct);
    if (wakeErr != 0)
    {
        key = k_spin_lock(&mLock);
        mRemainingSteps = 0U;
        mState = MotionState::Idle;
        mReason = CompletionReason::None;
        k_spin_unlock(&mLock, key);
        return wakeErr;
    }

    key = k_spin_lock(&mLock);
    mDriverEnergized = true;
    if (mReason == CompletionReason::Stopped)
    {
        mState = MotionState::Completing;
        k_spin_unlock(&mLock, key);
        (void)submitCompletionWork();
        return 0;
    }

    const int schedErr = k_work_reschedule_for_queue(&mWorkQueue, &mSettleWork.work, K_MSEC(DRIVER_SETTLE_TIME_MS));
    if (schedErr < 0)
    {
        mDriverEnergized = false;
        mRemainingSteps = 0U;
        mState = MotionState::Idle;
        mReason = CompletionReason::None;
        k_spin_unlock(&mLock, key);
        LOG_ERR("Failed to schedule driver settle work: %d", schedErr);
        disableDriver();
        return schedErr;
    }

    k_spin_unlock(&mLock, key);
    return 0;
}

int Motor::wakeAndEnableDriver(bool forward, uint8_t powerPct)
{
    if (powerPct == 0U || powerPct > MAX_POWER_PCT)
    {
        LOG_ERR("Invalid power percentage: %u", powerPct);
        return -EINVAL;
    }

    int err = setVref(powerPct);
    if (err != 0)
    {
        LOG_ERR("Failed to configure VREF PWM: %d", err);
        return err;
    }

    err = mDriver.setDirection(INVERT_DIRECTION ? !forward : forward);
    if (err == 0)
    {
        err = mDriver.setSleep(false);
    }
    if (err == 0)
    {
        err = mDriver.setEnable(true);
    }
    if (err != 0)
    {
        LOG_ERR("Failed to wake/enable stepper driver: %d", err);
        disableDriver();
        return err;
    }

    return 0;
}

int Motor::checkFaultAndArmIrq()
{
    bool faulted = false;
    int err = mDriver.isFaultActive(faulted);
    if (err != 0 || faulted)
    {
        LOG_ERR("Stepper driver fault detected after settle (err=%d, faulted=%d)", err, faulted ? 1 : 0);
        return (err != 0) ? err : -EIO;
    }

    err = mDriver.enableFaultIrq();
    if (err != 0)
    {
        LOG_ERR("Failed to enable fault IRQ: %d", err);
        return err;
    }

    // Re-check fault pin after arming IRQ to close any edge-trigger race window.
    err = mDriver.isFaultActive(faulted);
    if (err != 0 || faulted)
    {
        LOG_ERR("Stepper driver fault detected after arming IRQ (err=%d, faulted=%d)", err, faulted ? 1 : 0);
        (void)mDriver.disableFaultIrq();
        return (err != 0) ? err : -EIO;
    }

    return 0;
}

int Motor::submitCompletionWork(k_timeout_t delay)
{
    const int submitErr = k_work_reschedule_for_queue(&mWorkQueue, &mCompletionWork.work, delay);
    if (submitErr < 0)
    {
        LOG_ERR("Failed to schedule completion work: %d", submitErr);
        k_spinlock_key_t key = k_spin_lock(&mLock);
        const bool shouldDisable = mDriverEnergized;
        mDriverEnergized = false;
        mRemainingSteps = 0U;
        mState = MotionState::Idle;
        mReason = CompletionReason::None;
        k_spin_unlock(&mLock, key);
        if (shouldDisable)
        {
            disableDriver();
        }
        return submitErr;
    }
    return 0;
}

void Motor::settleTask()
{
    k_spinlock_key_t key = k_spin_lock(&mLock);
    if (mState != MotionState::Starting)
    {
        k_spin_unlock(&mLock, key);
        return;
    }
    if (mReason == CompletionReason::Stopped)
    {
        mState = MotionState::Completing;
        k_spin_unlock(&mLock, key);
        (void)submitCompletionWork();
        return;
    }
    k_spin_unlock(&mLock, key);

    const int armErr = checkFaultAndArmIrq();

    key = k_spin_lock(&mLock);
    if (mState != MotionState::Starting)
    {
        k_spin_unlock(&mLock, key);
        return;
    }

    CompletionReason abortReason = CompletionReason::None;
    if (mReason == CompletionReason::Stopped)
    {
        abortReason = CompletionReason::Stopped;
    }
    else if (armErr != 0 || mReason == CompletionReason::Fault)
    {
        abortReason = CompletionReason::Fault;
    }
    else
    {
        mState = MotionState::Moving;
        const int startErr = mTimer.start(mFirstIntervalNs);
        if (startErr != 0)
        {
            abortReason = CompletionReason::TimerError;
            mState = MotionState::Completing;
            mReason = abortReason;
            k_spin_unlock(&mLock, key);
            LOG_ERR("Failed to start step timer: %d", startErr);
            (void)submitCompletionWork();
            return;
        }
        k_spin_unlock(&mLock, key);
        return;
    }

    mState = MotionState::Completing;
    mReason = abortReason;
    k_spin_unlock(&mLock, key);
    (void)submitCompletionWork();
}

void Motor::disableDriver()
{
    const int irqErr = mDriver.disableFaultIrq();
    if (irqErr != 0)
    {
        LOG_ERR("Failed to disable fault IRQ: %d", irqErr);
    }

    const int enErr = mDriver.setEnable(false);
    if (enErr != 0)
    {
        LOG_ERR("Failed to disable stepper outputs: %d", enErr);
    }

    const int slpErr = mDriver.setSleep(true);
    if (slpErr != 0)
    {
        LOG_ERR("Failed to enter driver sleep mode: %d", slpErr);
    }

    const int vrefErr = setVref(0U);
    if (vrefErr != 0)
    {
        LOG_ERR("Failed to zero VREF PWM: %d", vrefErr);
    }
}

int Motor::setVref(uint8_t powerPct)
{
    if (powerPct > MAX_POWER_PCT)
    {
        LOG_ERR("Power percentage out of range: %u", powerPct);
        return -EINVAL;
    }

    // Scale VREF PWM pulse width from the active driver's rated duty cycle (per-mille).
    const uint64_t ratedDutyPerMille = static_cast<uint64_t>(mDriver.ratedVrefDutyPerMille());
    const uint32_t pulseNs =
        static_cast<uint32_t>((static_cast<uint64_t>(powerPct) * ratedDutyPerMille * VREF_PWM_PERIOD_NS) / 100000ULL);
    const int err = mDriver.setVrefPwm(VREF_PWM_PERIOD_NS, pulseNs);
    if (err != 0)
    {
        LOG_ERR("Failed to set VREF PWM (pulse=%u ns): %d", pulseNs, err);
        return err;
    }

    return 0;
}

uint32_t Motor::computeInitialIntervalAndRamp(uint8_t speed)
{
    const uint32_t clampedSpeed = (speed == 0U) ? 1U : ((speed > MAX_SPEED) ? MAX_SPEED : speed);
    mTargetIntervalNs =
        INTERVAL_MIN_NS +
        static_cast<uint32_t>((static_cast<uint64_t>(INTERVAL_MAX_NS - INTERVAL_MIN_NS) * (MAX_SPEED - clampedSpeed)) /
                              MAX_SPEED);
    mRampStepIndex = 0U;
    mRampTotalSteps = 0U;
    mRampStartFreqMHz = 0U;
    mRampTargetFreqMHz = 0U;

    if (mTargetIntervalNs >= RAMP_START_INTERVAL_NS)
    {
        return mTargetIntervalNs;
    }

    const uint32_t startFreqMHz = static_cast<uint32_t>(MILLIHERTZ_PER_NS_NUMERATOR / RAMP_START_INTERVAL_NS);
    const uint32_t targetFreqMHz = static_cast<uint32_t>(MILLIHERTZ_PER_NS_NUMERATOR / mTargetIntervalNs);
    const uint32_t maxFreqMHz = static_cast<uint32_t>(MILLIHERTZ_PER_NS_NUMERATOR / INTERVAL_MIN_NS);
    const uint32_t maxFreqSpanMHz = (maxFreqMHz > startFreqMHz) ? (maxFreqMHz - startFreqMHz) : 1U;
    const uint32_t targetSpanMHz = (targetFreqMHz > startFreqMHz) ? (targetFreqMHz - startFreqMHz) : 1U;

    const uint32_t rampSteps =
        static_cast<uint32_t>((static_cast<uint64_t>(RAMP_MAX_STEPS) * targetSpanMHz) / maxFreqSpanMHz);
    mRampStartFreqMHz = startFreqMHz;
    mRampTargetFreqMHz = targetFreqMHz;
    mRampTotalSteps = (rampSteps > 0U) ? rampSteps : 1U;
    return RAMP_START_INTERVAL_NS;
}

uint32_t Motor::computeNextRampInterval()
{
    if (mRampTotalSteps == 0U || mRampStepIndex >= mRampTotalSteps)
    {
        return mTargetIntervalNs;
    }

    mRampStepIndex++;
    if (mRampStepIndex >= mRampTotalSteps || mRampTargetFreqMHz <= mRampStartFreqMHz)
    {
        return mTargetIntervalNs;
    }

    const uint64_t freqDelta = static_cast<uint64_t>(mRampTargetFreqMHz - mRampStartFreqMHz);
    const uint32_t freqMHz = mRampStartFreqMHz + static_cast<uint32_t>((freqDelta * mRampStepIndex) / mRampTotalSteps);
    return (freqMHz > 0U) ? static_cast<uint32_t>(MILLIHERTZ_PER_NS_NUMERATOR / freqMHz) : mTargetIntervalNs;
}

void Motor::finishFromIsrLocked(CompletionReason reason, k_spinlock_key_t key)
{
    (void)mTimer.stop();
    mState = MotionState::Completing;
    mReason = reason;
    // Hold coils energized briefly on normal completion so the rotor settles onto the 45 deg
    // home phase before nSLEEP cuts power (prevents losing 1 electrical cycle / 4 full steps).
    const k_timeout_t delay = (reason == CompletionReason::Completed) ? K_MSEC(DRIVER_HOLD_TIME_MS) : K_NO_WAIT;
    k_spin_unlock(&mLock, key);
    (void)k_work_reschedule_for_queue(&mWorkQueue, &mCompletionWork.work, delay);
}

// Runs in hardware counter alarm ISR context: only non-sleeping ISR-safe primitives
// (k_spin_lock, direct register GPIO/counter ops, k_work_submit) are permitted here.
void Motor::onStepTimerTick()
{
    k_spinlock_key_t key = k_spin_lock(&mLock);
    if (mState != MotionState::Moving || mRemainingSteps == 0U)
    {
        k_spin_unlock(&mLock, key);
        return;
    }

    if (mDriver.pulseStep() != 0)
    {
        finishFromIsrLocked(CompletionReason::TimerError, key);
        return;
    }

    mActualSteps += mStepDir;
    mRemainingSteps--;

    if (mRemainingSteps == 0U)
    {
        finishFromIsrLocked(CompletionReason::Completed, key);
        return;
    }

    if (mTimer.scheduleNext(computeNextRampInterval()) != 0)
    {
        finishFromIsrLocked(CompletionReason::TimerError, key);
        return;
    }

    k_spin_unlock(&mLock, key);
}

// Runs in GPIO fault ISR context: only non-sleeping ISR-safe primitives are permitted here.
void Motor::onDriverFault()
{
    k_spinlock_key_t key = k_spin_lock(&mLock);
    (void)mTimer.stop();
    (void)mDriver.disableFaultIrq();

    if (mState == MotionState::Starting)
    {
        mReason = CompletionReason::Fault;
        k_spin_unlock(&mLock, key);
        return;
    }

    if (mState == MotionState::Completing && mReason == CompletionReason::Completed)
    {
        mReason = CompletionReason::Fault;
        k_spin_unlock(&mLock, key);
        (void)k_work_reschedule_for_queue(&mWorkQueue, &mCompletionWork.work, K_NO_WAIT);
        return;
    }

    if (mState != MotionState::Moving)
    {
        k_spin_unlock(&mLock, key);
        return;
    }

    mState = MotionState::Completing;
    mReason = CompletionReason::Fault;
    k_spin_unlock(&mLock, key);
    (void)k_work_reschedule_for_queue(&mWorkQueue, &mCompletionWork.work, K_NO_WAIT);
}

void Motor::completionTask()
{
    k_spinlock_key_t key = k_spin_lock(&mLock);
    if (mState != MotionState::Completing || mReason == CompletionReason::None)
    {
        k_spin_unlock(&mLock, key);
        return;
    }

    const int32_t actualSteps = mActualSteps;
    const int32_t preMoveSteps = mPreMoveSteps;
    const bool shouldDisableDriver = mDriverEnergized;
    const float previousPosition = mCurrentPosition.value_or(0.0f);
    k_spin_unlock(&mLock, key);

    if (shouldDisableDriver)
    {
        disableDriver();
    }

    const bool positionChanged = (actualSteps != preMoveSteps);
    const float newPosition = positionChanged ? (static_cast<float>(actualSteps) / STEPS_PER_UNIT) : previousPosition;
    if (positionChanged)
    {
        savePlungerPosition(newPosition);
    }

    key = k_spin_lock(&mLock);
    if (mState != MotionState::Completing || mReason == CompletionReason::None)
    {
        k_spin_unlock(&mLock, key);
        return;
    }
    // Re-read mReason after disableDriver() has masked the fault IRQ so any fault that fired
    // during the hold window or immediately before disableDriver() is never dropped.
    const CompletionReason finalReason = mReason;
    // Preserve mActualSteps even on fault/timer error so delivered insulin and plunger
    // position stay a conservative upper bound for IOB and reservoir tracking.
    if (positionChanged)
    {
        mCurrentPosition = newPosition;
    }
    mDriverEnergized = false;
    mRemainingSteps = 0U;
    mState = MotionState::Idle;
    mReason = CompletionReason::None;
    k_spin_unlock(&mLock, key);

    const bool isError = (finalReason == CompletionReason::Fault || finalReason == CompletionReason::TimerError);
    const float delivered = positionChanged ? (newPosition - previousPosition) : 0.0f;
    if (isError)
    {
        LOG_ERR("Motor move aborted due to %s (delivered=%.4f U, position=%.4f U)",
                (finalReason == CompletionReason::Fault) ? "driver fault" : "timer error",
                static_cast<double>(delivered), static_cast<double>(newPosition));
    }
    mCallback.onMotorCompleted(delivered, newPosition, finalReason == CompletionReason::Stopped, isError);
}

int Motor::loadCb(const char *key, size_t len, settings_read_cb readCb, void *cbArg)
{
    if (key == nullptr || readCb == nullptr)
    {
        LOG_ERR("Invalid settings load callback arguments");
        return -EINVAL;
    }

    if (strcmp(key, SETTINGS_PLUNGER_POS_KEY) != 0)
    {
        // Skip sibling keys under the "ib" subtree (e.g. "ib/phase") so Zephyr's
        // settings_load_subtree_direct() continues walking to "ib/plPos".
        return 0;
    }

    StoredPosition stored{};
    if (len != sizeof(stored))
    {
        LOG_WRN("Ignoring plunger position setting with unexpected size: %zu (expected %zu)", len, sizeof(stored));
        return 0;
    }

    const ssize_t readLen = readCb(cbArg, &stored, sizeof(stored));
    if (readLen != static_cast<ssize_t>(sizeof(stored)))
    {
        LOG_ERR("Failed to read plunger position from settings: %d", static_cast<int>(readLen));
        return -EIO;
    }

    const float position = stored.position;
    if (stored.crc != positionCrc(position))
    {
        LOG_ERR("Saved plunger position is damaged");
        return -EILSEQ;
    }
    if (!std::isfinite(position))
    {
        LOG_ERR("Saved plunger position is not finite");
        return -EINVAL;
    }

    int64_t alignedSteps64 = 0;
    if (!unitsToAlignedStepsChecked(position, mDriver.stepAlignment(), alignedSteps64))
    {
        LOG_ERR("Saved plunger position is out of range");
        return -ERANGE;
    }
    const int32_t alignedSteps = static_cast<int32_t>(alignedSteps64);
    mActualSteps = alignedSteps;
    mCurrentPosition = static_cast<float>(alignedSteps) / STEPS_PER_UNIT;
    return 0;
}
