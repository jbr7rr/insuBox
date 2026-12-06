#include <cmath>
#include <pump/insubox/motor/Motor.h>

#define LOG_LEVEL LOG_LEVEL_DBG
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_motor);

namespace
{
    // Motor settings, for motor: m3, ratio 1:298
    constexpr auto STEPPER_MICRO_STEP = STEPPER_MICRO_STEP_1;
#ifdef CONFIG_IB_PUMP_INSUBOX_MOTOR_M3_1_298
    constexpr auto INTERVAL_MAX = (15000000 / STEPPER_MICRO_STEP);
    constexpr auto INTERVAL_MIN = (750000 / STEPPER_MICRO_STEP);
    constexpr auto FULL_STEPS_PER_UNIT = 1090;
    constexpr auto STEPS_PER_UNIT = (STEPPER_MICRO_STEP * FULL_STEPS_PER_UNIT);
#elif defined(CONFIG_IB_PUMP_INSUBOX_MOTOR_M3_1_50)
#warn "This motor is very likely to skip steps, use only for testing!"
    // Note: This motor skips steps very easily under load, maybe one can fine tune the settings to get it to work
    // properly, but that is unlikely. For now we go with the slower 1:298 motor
    constexpr auto INTERVAL_MAX = (90000000 / STEPPER_MICRO_STEP);
    constexpr auto INTERVAL_MIN = (500000 / STEPPER_MICRO_STEP);
    constexpr auto FULL_STEPS_PER_UNIT = 183;
    constexpr auto STEPS_PER_UNIT = (STEPPER_MICRO_STEP * FULL_STEPS_PER_UNIT);
#else
#error "No motor configuration selected"
#endif

    constexpr uint64_t RAMP_START_INTERVAL_NS = (2 * INTERVAL_MIN);
    constexpr uint8_t RAMP_STEPS = 8;
    constexpr int RAMP_STEP_INTERVAL_MS = 20;

    // DRV8428 resets its internal indexer to the 45 deg home state whenever nSLEEP goes low
    // (stepper_disable()). Aligning commanded steps and target positions to a full 4-full-step
    // electrical cycle prevents systematic +/-1 full-step rotor slip on every wake-up.
    constexpr int32_t INDEXER_CYCLE_STEPS = 4 * static_cast<int32_t>(STEPPER_MICRO_STEP);
    static_assert(INDEXER_CYCLE_STEPS > 0, "Indexer cycle step count must be positive");

    int32_t unitsToAlignedSteps(float units)
    {
        const double rawCycles = (static_cast<double>(units) * STEPS_PER_UNIT) / INDEXER_CYCLE_STEPS;
        return static_cast<int32_t>(std::llround(rawCycles)) * INDEXER_CYCLE_STEPS;
    }

    constexpr char SETTINGS_SUB_KEY[] = "ib";
    constexpr char SETTINGS_PLUNGER_POS_KEY[] = "plPos";
    constexpr char SETTINGS_PLUNGER_POS_FULL_KEY[] = "ib/plPos";
}

Motor::Motor(IMotorCallback &callback) : mCallback(callback)
{
    if (!device_is_ready(mPwmStepVref.dev))
    {
        LOG_ERR("PWM device not ready");
    }

    if (!device_is_ready(mStepperCtrlDev))
    {
        LOG_ERR("Stepper controller not ready");
    }

    if (!device_is_ready(mStepperDrvDev))
    {
        LOG_ERR("Stepper driver not ready");
    }

    // Ensure the stepper timing counter is halted before registering callbacks
    // or configuring the step interval (ESP32 counter driver leaves the timer
    // running after init).
    int stopErr = stepper_ctrl_stop(mStepperCtrlDev);
    if (stopErr != 0)
    {
        LOG_WRN("Failed to stop stepper controller during init: %d", stopErr);
    }

    mRampWork.motor = this;
    k_work_init_delayable(&mRampWork.work, [](struct k_work *work) {
        struct k_work_delayable *dwork = k_work_delayable_from_work(work);
        RampWork *rampWork = CONTAINER_OF(dwork, RampWork, work);
        if (rampWork->motor != nullptr)
        {
            rampWork->motor->rampTask();
        }
    });

    stepper_ctrl_set_event_cb(mStepperCtrlDev, ctrlCallback, this);
    stepper_set_event_cb(mStepperDrvDev, drvCallback, this);
    stepper_set_micro_step_res(mStepperDrvDev, STEPPER_MICRO_STEP);

    settings_subsys_init();
    settings_load_subtree_direct(
        SETTINGS_SUB_KEY,
        [](const char *key, size_t len, settings_read_cb read_cb, void *cb_arg, void *param) {
            return static_cast<Motor *>(param)->loadCb(key, len, read_cb, cb_arg, param);
        },
        this);
}

Motor::~Motor()
{
    cancelRamp();
}

int Motor::deliver(float units, uint8_t speed, uint8_t powerPct)
{
    if (!std::isfinite(units) || units <= 0.0f)
    {
        LOG_ERR("Invalid delivery units: %.4f", static_cast<double>(units));
        return -EINVAL;
    }

    const int32_t steps = unitsToAlignedSteps(units);
    if (steps <= 0)
    {
        LOG_ERR("Delivery units %.4f quantize to zero steps", static_cast<double>(units));
        return -EINVAL;
    }

    int err = prepareForMove(speed, powerPct);
    if (err)
    {
        return err;
    }

    LOG_INF("Delivering %.2f units (%d steps) at speed %d with power %d%%", static_cast<double>(units), steps, speed,
            powerPct);
    err = stepper_ctrl_move_by(mStepperCtrlDev, steps);
    if (err)
    {
        LOG_ERR("Failed to move motor: %d", err);
        cancelRamp();
        stepper_disable(mStepperDrvDev);
        setVref(0);
        return err;
    }

    startRampIfNeeded();
    return 0;
}

int Motor::moveToPosition(float units, uint8_t speed, uint8_t powerPct)
{
    if (!std::isfinite(units))
    {
        LOG_ERR("Invalid target position");
        return -EINVAL;
    }

    int err = prepareForMove(speed, powerPct);
    if (err)
    {
        return err;
    }

    const int32_t targetSteps = unitsToAlignedSteps(units);
    err = stepper_ctrl_move_to(mStepperCtrlDev, targetSteps);
    if (err)
    {
        LOG_ERR("Failed to move motor: %d", err);
        cancelRamp();
        stepper_disable(mStepperDrvDev);
        setVref(0);
        return err;
    }

    startRampIfNeeded();
    return 0;
}

void Motor::stop()
{
    // Stop the motor immediately
    LOG_INF("Stopping motor");
    cancelRamp();

    int err = stepper_ctrl_stop(mStepperCtrlDev);
    if (err)
    {
        LOG_ERR("Failed to stop motor: %d", err);
        return;
    }
    return;
}

int Motor::setPosition(float position)
{
    if (!std::isfinite(position))
    {
        LOG_ERR("Invalid position value");
        return -EINVAL;
    }

    const int32_t alignedSteps = unitsToAlignedSteps(position);
    const float alignedPosition = static_cast<float>(alignedSteps) / STEPS_PER_UNIT;
    LOG_INF("Setting position to %.2f (aligned %.4f, %d steps)", static_cast<double>(position),
            static_cast<double>(alignedPosition), alignedSteps);

    int err = stepper_ctrl_set_reference_position(mStepperCtrlDev, alignedSteps);
    if (err)
    {
        LOG_ERR("Failed to set reference position: %d", err);
        return err;
    }

    mCurrentPosition = alignedPosition;
    int saveErr = settings_save_one(SETTINGS_PLUNGER_POS_FULL_KEY, &alignedPosition, sizeof(alignedPosition));
    if (saveErr < 0)
    {
        LOG_ERR("Failed to save plunger position to settings: %d", saveErr);
    }
    return 0;
}

void Motor::clearPosition()
{
    mCurrentPosition = std::nullopt;
    const int delErr = settings_delete(SETTINGS_PLUNGER_POS_FULL_KEY);
    if (delErr != 0 && delErr != -ENOENT)
    {
        LOG_ERR("Failed to delete plunger position from settings: %d", delErr);
    }
}

std::optional<float> Motor::getPosition() const
{
    return mCurrentPosition;
}

int Motor::prepareForMove(uint8_t speed, uint8_t powerPct)
{
    if (!mCurrentPosition.has_value())
    {
        LOG_ERR("Current position is not set");
        return -ENOENT;
    }

    if (speed > 100 || speed == 0 || powerPct > 150 || powerPct == 0)
    {
        LOG_ERR("Invalid input params: speed %d, powerPct %d", speed, powerPct);
        return -EINVAL;
    }

    cancelRamp();
    mFaulted.store(false);

    int err = setVref(powerPct);
    if (err)
    {
        LOG_ERR("Failed to enable Vref: %d", err);
        return err;
    }

    const uint64_t targetIntervalNs = static_cast<uint64_t>(INTERVAL_MIN) +
                                      (static_cast<uint64_t>(INTERVAL_MAX - INTERVAL_MIN) * (100 - speed)) / 100;
    uint64_t initialIntervalNs = targetIntervalNs;
    if (targetIntervalNs < RAMP_START_INTERVAL_NS)
    {
        initialIntervalNs = RAMP_START_INTERVAL_NS;
        mRampStartIntervalNs = RAMP_START_INTERVAL_NS;
        mRampTargetIntervalNs = targetIntervalNs;
        mRampStep = 0;
        mRampActive.store(true);
    }

    err = stepper_ctrl_set_microstep_interval(mStepperCtrlDev, initialIntervalNs);
    if (err)
    {
        LOG_ERR("Failed to set microstep interval: %d", err);
        cancelRamp();
        setVref(0);
        return err;
    }

    err = stepper_enable(mStepperDrvDev);
    if (err)
    {
        LOG_ERR("Failed to enable motor: %d", err);
        cancelRamp();
        setVref(0);
        return err;
    }

    // Wait for VREF RC filter (R_eq = 5 kOhm, C = 1 uF -> tau = 5 ms, 5*tau = 25 ms)
    // and DRV8428 nSLEEP wake-up (1.2 ms) to settle before starting step pulses.
    constexpr int DRIVER_SETTLE_TIME_MS = 25;
    k_sleep(K_MSEC(DRIVER_SETTLE_TIME_MS));

    return 0;
}

void Motor::startRampIfNeeded()
{
    if (!mRampActive.load())
    {
        return;
    }

    if (mRampTargetIntervalNs == 0 || mRampStartIntervalNs <= mRampTargetIntervalNs)
    {
        LOG_ERR("Invalid ramp interval config: start=%llu, target=%llu",
                static_cast<unsigned long long>(mRampStartIntervalNs),
                static_cast<unsigned long long>(mRampTargetIntervalNs));
        cancelRamp();
        return;
    }

    k_work_reschedule(&mRampWork.work, K_MSEC(RAMP_STEP_INTERVAL_MS));
}

void Motor::cancelRamp()
{
    mRampActive.store(false);
    k_work_cancel_delayable(&mRampWork.work);
}

void Motor::rampTask()
{
    if (!mRampActive.load())
    {
        return;
    }

    if (mRampStartIntervalNs == 0 || mRampTargetIntervalNs == 0 || mRampStep >= RAMP_STEPS)
    {
        LOG_ERR("Invalid ramp state: step=%u, start=%llu, target=%llu", mRampStep,
                static_cast<unsigned long long>(mRampStartIntervalNs),
                static_cast<unsigned long long>(mRampTargetIntervalNs));
        mRampActive.store(false);
        return;
    }

    bool isMoving = false;
    int err = stepper_ctrl_is_moving(mStepperCtrlDev, &isMoving);
    if (err != 0 || !isMoving)
    {
        mRampActive.store(false);
        return;
    }

    mRampStep++;
    const double startFreq = 1e9 / static_cast<double>(mRampStartIntervalNs);
    const double targetFreq = 1e9 / static_cast<double>(mRampTargetIntervalNs);
    const double currentFreq = startFreq + ((targetFreq - startFreq) * mRampStep) / RAMP_STEPS;
    const uint64_t nextIntervalNs =
        (mRampStep >= RAMP_STEPS) ? mRampTargetIntervalNs : static_cast<uint64_t>(std::llround(1e9 / currentFreq));

    err = stepper_ctrl_set_microstep_interval(mStepperCtrlDev, nextIntervalNs);
    if (err != 0)
    {
        LOG_ERR("Failed to update ramp microstep interval: %d", err);
        mRampActive.store(false);
        return;
    }

    if (mRampStep < RAMP_STEPS)
    {
        k_work_reschedule(&mRampWork.work, K_MSEC(RAMP_STEP_INTERVAL_MS));
    }
    else
    {
        mRampActive.store(false);
    }
}

int Motor::setVref(uint8_t powerPct)
{
    // Allow some overdrive
    if (powerPct > 150)
    {
        LOG_ERR("Power percentage out of range");
        return -EINVAL;
    }
    /**
     * From the DRV8428 datasheet:
     * The chopping current (IFS) can be calculated as IFS (A) = VREF (V) / KV (V/A) = VREF (V) / 3 (V/A).
     * We have a voltage divider which halves the vdd (which is 3v3) to 1.65.
     * So 100% Duty cycle = 1.65 / 3 = 0.55A
     *
     * The motor is rated for 160mA per phase
     * So we can set the current to 160mA / 0.55A = 29% of the max current.
     *
     * PWM Freq: 100kHz
     */

    constexpr float DUTY_CYCLE_MAX_RATED_CURRENT = 0.3f;
    float dutyCycleFactor = powerPct * DUTY_CYCLE_MAX_RATED_CURRENT / 100.0f;

    uint32_t period = 10000;
    uint32_t pulse = static_cast<uint32_t>((period * dutyCycleFactor));
    int ret = pwm_set_dt(&mPwmStepVref, period, pulse);
    if (ret)
    {
        return ret;
    }
    return 0;
}

void Motor::ctrlCallback(const struct device *dev, enum stepper_ctrl_event event, void *userData)
{
    LOG_INF("Controller callback triggered with event %d", event);

    Motor *motor = static_cast<Motor *>(userData);
    if (dev == nullptr || motor == nullptr)
    {
        LOG_ERR("Invalid controller callback arguments");
        return;
    }

    if (motor->mFaulted.exchange(false))
    {
        LOG_WRN("Ignoring controller event %d after driver fault", event);
        motor->cancelRamp();
        stepper_disable(motor->mStepperDrvDev);
        motor->setVref(0);
        return;
    }

    const bool stopped = (event == STEPPER_CTRL_EVENT_STOPPED);
    bool error = false;
    const float previousPosition = motor->mCurrentPosition.value_or(0.0f);
    int32_t stepperPos = 0;
    const int err = stepper_ctrl_get_actual_position(dev, &stepperPos);
    if (err != 0)
    {
        LOG_ERR("Failed to get actual position: %d", err);
        error = true;
    }
    else
    {
        const float newPosition = static_cast<float>(stepperPos) / STEPS_PER_UNIT;
        motor->mCurrentPosition = newPosition;
        const int saveErr = settings_save_one(SETTINGS_PLUNGER_POS_FULL_KEY, &newPosition, sizeof(newPosition));
        if (saveErr < 0)
        {
            LOG_ERR("Failed to save plunger position to settings: %d", saveErr);
        }
    }

    motor->cancelRamp();
    stepper_disable(motor->mStepperDrvDev);
    motor->setVref(0);
    const float currentPosition = motor->mCurrentPosition.value_or(previousPosition);
    motor->mCallback.onMotorCompleted(currentPosition - previousPosition, currentPosition, stopped, error);
}

void Motor::drvCallback(const struct device *dev, enum stepper_event event, void *userData)
{
    // Handle stepper hardware driver events (stall, fault)
    LOG_INF("Driver callback triggered with event %d", event);

    Motor *motor = static_cast<Motor *>(userData);
    if (motor == nullptr)
    {
        LOG_ERR("Motor ptr is null");
        return;
    }

    switch (event)
    {
    case STEPPER_EVENT_STALL_DETECTED:
        LOG_ERR("STEPPER_EVENT_STALL_DETECTED");
        break;
    case STEPPER_EVENT_FAULT_DETECTED:
        LOG_ERR("STEPPER_EVENT_FAULT_DETECTED");
        break;
    }

    // TODO: Maybe separate enable/disable methods?
    motor->mFaulted.store(true);
    motor->cancelRamp();
    const int stopErr = stepper_ctrl_stop(motor->mStepperCtrlDev);
    if (stopErr != 0)
    {
        LOG_ERR("Failed to stop stepper controller on driver fault: %d", stopErr);
    }
    stepper_disable(dev);
    motor->setVref(0);
    float previousPosition = motor->mCurrentPosition.value_or(0.0f);
    motor->mCallback.onMotorCompleted(0.0f, previousPosition, false, true);
}

int Motor::loadCb(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg, void *param)
{
    (void)param;

    if (key == nullptr || read_cb == nullptr)
    {
        LOG_ERR("Invalid settings load callback arguments");
        return -EINVAL;
    }

    // Load the settings from the settings subsystem
    if (strcmp(key, SETTINGS_PLUNGER_POS_KEY) == 0)
    {
        if (len != sizeof(float))
        {
            LOG_WRN("Ignoring plunger position setting with unexpected size: %zu (expected %zu)", len, sizeof(float));
            return 0;
        }
        LOG_DBG("Loading plunger position");
        float position = 0.0f;
        ssize_t readLen = read_cb(cb_arg, &position, sizeof(position));
        if (readLen != static_cast<ssize_t>(sizeof(position)))
        {
            LOG_ERR("Failed to read plunger position from settings: %d", static_cast<int>(readLen));
            return -EIO;
        }
        if (setPosition(position) != 0)
        {
            LOG_ERR("Failed to restore saved plunger position");
            return -EINVAL;
        }
    }
    else
    {
        LOG_ERR("Unknown key: %s", key);
        return -ENOENT;
    }

    return 0;
}
