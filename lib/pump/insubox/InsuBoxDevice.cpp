#include <pump/insubox/InsuBoxDevice.h>
#include <zephyr/kernel.h>

#include <cerrno>
#include <cmath>

#define LOG_LEVEL LOG_LEVEL_DBG
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_insubox_pump_device);

namespace
{
    constexpr uint16_t KNOWN_POS_MAX_HOMING_STEPS = 25;
    constexpr float HOMING_STEP_UNITS = 2.0f;
    constexpr uint16_t UNKNOWN_POS_MAX_HOMING_STEPS =
        static_cast<uint16_t>((CONFIG_IB_PUMP_RESERVOIR_VOLUME / static_cast<int>(HOMING_STEP_UNITS)) + 10);
} // namespace

#ifdef CONFIG_IB_PUMP_INSUBOX_MOTOR_SHELL
std::atomic<InsuBoxDevice *> InsuBoxDevice::sInstance = nullptr;
#endif

InsuBoxDevice::InsuBoxDevice(IPumpDeviceCallback &pumpDeviceCallback)
    : mPumpDeviceCallback(pumpDeviceCallback), mMotor(createMotorInstance(*this, initWorkQueue())),
      mPosSensor(createPosSensorInstance())
{
    LOG_DBG("InsuBoxDevice constructor");

#ifdef CONFIG_IB_PUMP_INSUBOX_MOTOR_SHELL
    sInstance.store(this, std::memory_order_release);
#endif

    mBolusTask.device = this;
    mBolusTask.completed = true;
    k_work_init_delayable(&mBolusTask.work, [](struct k_work *work) {
        auto *task = CONTAINER_OF(work, BolusTask, work);
        task->device->bolusTask();
    });

    mRetractTask.mDevice = this;
    k_work_init_delayable(&mRetractTask.work, [](struct k_work *work) {
        auto *container = CONTAINER_OF(work, SimpleTask, work);
        container->mDevice->retractTask();
    });

    mCalSensorTask.mDevice = this;
    k_work_init_delayable(&mCalSensorTask.work, [](struct k_work *work) {
        auto *container = CONTAINER_OF(work, SimpleTask, work);
        container->mDevice->calSensorTask();
    });

    mPrimeTask.mDevice = this;
    k_work_init_delayable(&mPrimeTask.work, [](struct k_work *work) {
        auto *container = CONTAINER_OF(work, SimpleTask, work);
        container->mDevice->primeTask();
    });
}

InsuBoxDevice::~InsuBoxDevice()
{
    LOG_DBG("InsuBoxDevice destructor");
#ifdef CONFIG_IB_PUMP_INSUBOX_MOTOR_SHELL
    InsuBoxDevice *expected = this;
    (void)sInstance.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
#endif
    struct k_work_sync sync = {};
    (void)k_work_cancel_delayable_sync(&mBolusTask.work, &sync);
    (void)k_work_cancel_delayable_sync(&mRetractTask.work, &sync);
    (void)k_work_cancel_delayable_sync(&mCalSensorTask.work, &sync);
    (void)k_work_cancel_delayable_sync(&mPrimeTask.work, &sync);
    (void)k_work_queue_drain(&mWorkQueue, true);
}

bool InsuBoxDevice::tryAcquireState(State newState)
{
    if (newState == State::IDLE)
    {
        LOG_ERR("Cannot acquire IDLE state");
        return false;
    }

    State expected = State::IDLE;
    if (!mState.compare_exchange_strong(expected, newState, std::memory_order_acq_rel))
    {
        return false;
    }
    return true;
}

void InsuBoxDevice::init()
{
    LOG_DBG("InsuBoxDevice init");
}

void InsuBoxDevice::onBolusRequest(float amount, time_t timestamp)
{
    LOG_DBG("Bolus request: %.2f units at %lld", static_cast<double>(amount), timestamp);
    if (!tryAcquireState(State::DELIVERING_BOLUS))
    {
        LOG_ERR("Cannot handle bolus request, device is busy");
        return;
    }
    auto totalDelivered = mMotor.getPosition();
    if (totalDelivered.has_value() && totalDelivered.value() + amount > CONFIG_IB_PUMP_RESERVOIR_VOLUME)
    {
        amount = CONFIG_IB_PUMP_RESERVOIR_VOLUME - totalDelivered.value();
        LOG_WRN("Requested bolus exceeds reservoir volume, adjusting to %.2f units", static_cast<double>(amount));
    }

    mBolusTask.requestedBolus = amount;
    mBolusTask.requestedTimestamp = timestamp;
    mBolusTask.deliveredBolus = 0.0f;
    mBolusTask.completed = false;
    k_work_reschedule_for_queue(&mWorkQueue, &mBolusTask.work, K_NO_WAIT);
}

void InsuBoxDevice::onStopBolusRequest()
{
    // TODO: Check if this syncs properly
    LOG_DBG("Stop bolus");
    k_work_cancel_delayable(&mBolusTask.work);
    mMotor.stop();
}

void InsuBoxDevice::onRetractRequest()
{
    LOG_DBG("Retract request");
    if (!tryAcquireState(State::RETRACTING))
    {
        LOG_ERR("Cannot handle retract request, device is busy");
        return;
    }
    mRetractState = {};
    k_work_reschedule_for_queue(&mWorkQueue, &mRetractTask.work, K_NO_WAIT);
}

void InsuBoxDevice::onPrimeRequest()
{
    LOG_DBG("Prime request");
    if (!tryAcquireState(State::PRIMING))
    {
        LOG_ERR("Cannot handle prime request, device is busy");
        return;
    }
    k_work_reschedule_for_queue(&mWorkQueue, &mPrimeTask.work, K_NO_WAIT);
}

void InsuBoxDevice::onMotorCompleted(float delivered, float position, bool stopped, bool error)
{
    LOG_DBG("Deliver completed: units: %.2f, position: %.2f, stopped: %d, error: %d", static_cast<double>(delivered),
            static_cast<double>(position), stopped, error);

    // TODO: Move to motor class? Or ensure that we save it also when we set pos manually

    if (mState == State::MANUAL_MOTOR)
    {
        LOG_INF("Manual motor move completed: delivered=%.2f, position=%.2f, stopped=%d, error=%d",
                static_cast<double>(delivered), static_cast<double>(position), stopped, error);
        mState.store(State::IDLE, std::memory_order_release);
        return;
    }

    if (mState == State::DELIVERING_BOLUS)
    {
        mBolusTask.deliveredBolus += delivered;
        mBolusTask.completed = (stopped || error);
        k_work_reschedule_for_queue(&mWorkQueue, &mBolusTask.work, K_NO_WAIT);
    }
    else if (error || stopped)
    {
        LOG_ERR("Motor %s in state %d, returning to IDLE", error ? "error" : "stopped",
                static_cast<int>(mState.load()));
        if (mState == State::RETRACTING &&
            (mRetractState.phase == HomingPhase::SEEK_STOP || mRetractState.phase == HomingPhase::BACKOFF))
        {
            mMotor.clearPosition();
        }
        mRetractState.phase = HomingPhase::IDLE;
        mState = State::IDLE;
    }
    else if (mState == State::RETRACTING)
    {
        k_work_reschedule_for_queue(&mWorkQueue, &mRetractTask.work, K_NO_WAIT);
    }
    else if (mState == State::CAL_SENSOR)
    {
        k_work_reschedule_for_queue(&mWorkQueue, &mCalSensorTask.work, K_NO_WAIT);
    }
    else if (mState == State::PRIMING)
    {
        k_work_reschedule_for_queue(&mWorkQueue, &mPrimeTask.work, K_NO_WAIT);
    }
    else
    {
        LOG_ERR("Whoops motor completed in unexpected state: %d", static_cast<int>(mState.load()));
        return;
    }
}

void InsuBoxDevice::bolusTask()
{
    LOG_DBG("Bolus work");

    // Validate sensor pos
    auto currentMotorposition = mMotor.getPosition();
    auto currentSensorPosition = mPosSensor.getPosition();
    constexpr float POSITION_TOLERANCE = 1.5f;

    float posDiff = std::fabs(currentMotorposition.value_or(0.0f) - currentSensorPosition.value_or(0.0f));
    if (posDiff > mMaxPlungerDifference)
    {
        LOG_WRN("Max plunger difference exceeded: %.2f > %.2f", static_cast<double>(posDiff),
                static_cast<double>(mMaxPlungerDifference));
        mMaxPlungerDifference = posDiff;
    }
    LOG_WRN("Motor pos: %.2f, sensor pos %.3f, diff: %.3f", static_cast<double>(currentMotorposition.value_or(0.0f)),
            static_cast<double>(currentSensorPosition.value_or(0.0f)), static_cast<double>(posDiff));

    if (posDiff > POSITION_TOLERANCE)
    {
        LOG_ERR("Motor position %.2f does not match sensor position %.2f, cannot deliver bolus",
                static_cast<double>(currentMotorposition.value_or(-99.0f)),
                static_cast<double>(currentSensorPosition.value_or(-95.0f)));
        // TODO: Error here
        mState = State::IDLE;
        mBolusTask.completed = true;
        sendBolusProgressUpdate();
        return;
    }

    // Check if bolus is completed
    float remainingBolus = mBolusTask.requestedBolus - mBolusTask.deliveredBolus;
    if (mBolusTask.completed || remainingBolus <= 0.01f)
    {
        LOG_DBG("Bolus completed");
        LOG_WRN("Max plunger difference: %.2f", static_cast<double>(mMaxPlungerDifference));

        mState = State::IDLE;
        mBolusTask.completed = true;
        sendBolusProgressUpdate();
        return;
    }

    constexpr int BOLUS_SPEED = 5;
    constexpr uint8_t BOLUS_POWER = 100;
    constexpr float BOLUS_DELIVERY_STEP = 0.25f;
    float bolusToDeliver = (remainingBolus > BOLUS_DELIVERY_STEP) ? BOLUS_DELIVERY_STEP : remainingBolus;
    int err = mMotor.deliver(bolusToDeliver, BOLUS_SPEED, BOLUS_POWER);
    if (err)
    {
        LOG_ERR("Failed to deliver bolus: %d", err);
        mState = State::IDLE;
        mBolusTask.completed = true;
    }

    sendBolusProgressUpdate();
}

void InsuBoxDevice::retractTask()
{
    LOG_DBG("Retract work (phase %d)", static_cast<int>(mRetractState.phase));

    if (mState != State::RETRACTING)
    {
        LOG_ERR("Invalid state for retract task: %d", static_cast<int>(mState.load()));
        return;
    }

    if (mRetractState.phase == HomingPhase::IDLE)
    {
        startRetract();
        return;
    }

    if (mRetractState.phase == HomingPhase::FAST_RETRACT)
    {
        mRetractState.phase = HomingPhase::SEEK_STOP;
        mRetractState.seekSteps = 0;
        mRetractState.maxSeekSteps = KNOWN_POS_MAX_HOMING_STEPS;
        mRetractState.stallCount = 0;
        mRetractState.lastReading = std::nullopt;
        stepBottomHoming();
        return;
    }

    if (mRetractState.phase == HomingPhase::SEEK_STOP)
    {
        stepBottomHoming();
        return;
    }

    if (mRetractState.phase != HomingPhase::BACKOFF)
    {
        LOG_ERR("Unexpected retract phase: %d", static_cast<int>(mRetractState.phase));
        mRetractState.phase = HomingPhase::IDLE;
        mState = State::IDLE;
        return;
    }

    finishRetract();
}

void InsuBoxDevice::startRetract()
{
    constexpr float SLOW_RETRACT_POSITION = 10.0f;
    constexpr int FAST_RETRACT_SPEED = 100;
    constexpr uint8_t FAST_RETRACT_POWER = 110;

    if (mState != State::RETRACTING || mRetractState.phase != HomingPhase::IDLE)
    {
        LOG_ERR("Invalid state for startRetract: state=%d, phase=%d", static_cast<int>(mState.load()),
                static_cast<int>(mRetractState.phase));
        mRetractState.phase = HomingPhase::IDLE;
        mState = State::IDLE;
        return;
    }

    std::optional<float> currentPosition = mMotor.getPosition();
    if (mPosSensor.isCalibrated())
    {
        const std::optional<float> sensorPosition = mPosSensor.getPosition();
        if (sensorPosition.has_value())
        {
            LOG_INF("Syncing motor position to sensor position %.2f for retract",
                    static_cast<double>(sensorPosition.value()));
            if (mMotor.setPosition(sensorPosition.value()) == 0)
            {
                currentPosition = sensorPosition;
            }
        }
    }

    if (currentPosition.has_value() && currentPosition.value() > SLOW_RETRACT_POSITION)
    {
        mRetractState.phase = HomingPhase::FAST_RETRACT;
        const int err = mMotor.moveToPosition(SLOW_RETRACT_POSITION, FAST_RETRACT_SPEED, FAST_RETRACT_POWER);
        if (err != 0)
        {
            LOG_ERR("Failed to start fast retract: %d", err);
            mRetractState.phase = HomingPhase::IDLE;
            mState = State::IDLE;
        }
        return;
    }

    mRetractState.phase = HomingPhase::SEEK_STOP;
    mRetractState.seekSteps = 0;
    mRetractState.maxSeekSteps =
        currentPosition.has_value() ? KNOWN_POS_MAX_HOMING_STEPS : UNKNOWN_POS_MAX_HOMING_STEPS;
    mRetractState.stallCount = 0;
    mRetractState.lastReading = std::nullopt;
    stepBottomHoming();
}

void InsuBoxDevice::stepBottomHoming()
{
    constexpr float HOMING_BACKOFF_UNITS = 0.25f;
    constexpr float HOMING_STALL_THRESHOLD = 20.0f; // 2.0 Gauss in 0.1 G scaled units
    constexpr uint8_t HOMING_STALL_CONSECUTIVE = 2;
    constexpr int HOMING_SPEED = 95;
    constexpr uint8_t HOMING_POWER = 75;
    constexpr uint8_t BACKOFF_POWER = 100;

    if (mState != State::RETRACTING || mRetractState.phase != HomingPhase::SEEK_STOP || mRetractState.maxSeekSteps == 0)
    {
        LOG_ERR("Invalid state for bottom homing: state=%d, phase=%d, maxSteps=%u", static_cast<int>(mState.load()),
                static_cast<int>(mRetractState.phase), mRetractState.maxSeekSteps);
        mRetractState.phase = HomingPhase::IDLE;
        mState = State::IDLE;
        return;
    }

    k_sleep(K_MSEC(50));
    const auto reading = mPosSensor.readRawValues();
    if (!reading.has_value())
    {
        LOG_ERR("Failed to read position sensors during homing");
        mMotor.clearPosition();
        mRetractState.phase = HomingPhase::IDLE;
        mState = State::IDLE;
        return;
    }

    if (mRetractState.lastReading.has_value())
    {
        const float delta = PosSensorMath::sensorDistance(*reading, *mRetractState.lastReading);
        LOG_DBG("Homing step %u: sensor delta %.1f", mRetractState.seekSteps, static_cast<double>(delta));
        mRetractState.stallCount = (delta < HOMING_STALL_THRESHOLD) ? (mRetractState.stallCount + 1) : 0;
    }
    mRetractState.lastReading = reading;

    int err = 0;
    if (mRetractState.stallCount >= HOMING_STALL_CONSECUTIVE)
    {
        LOG_INF("Bottom stop detected after %u homing steps", mRetractState.seekSteps);
        mRetractState.phase = HomingPhase::BACKOFF;
        err = mMotor.setPosition(-HOMING_BACKOFF_UNITS);
        err = (err == 0) ? mMotor.moveToPosition(0.0f, HOMING_SPEED, BACKOFF_POWER) : err;
    }
    else if (mRetractState.seekSteps >= mRetractState.maxSeekSteps)
    {
        LOG_ERR("Exceeded max homing steps (%u) without detecting bottom stop", mRetractState.maxSeekSteps);
        err = -ETIMEDOUT;
    }
    else
    {
        mRetractState.seekSteps++;
        err = mMotor.setPosition(HOMING_STEP_UNITS);
        err = (err == 0) ? mMotor.moveToPosition(0.0f, HOMING_SPEED, HOMING_POWER) : err;
    }

    if (err != 0)
    {
        LOG_ERR("Bottom homing failed: %d", err);
        mMotor.clearPosition();
        mRetractState.phase = HomingPhase::IDLE;
        mState = State::IDLE;
    }
}

void InsuBoxDevice::finishRetract()
{
    constexpr float POSITION_TOLERANCE = 1.5f;
    constexpr uint8_t MAX_RETRACT_RETRIES = 2;

    if (mState != State::RETRACTING || mRetractState.phase != HomingPhase::BACKOFF)
    {
        LOG_ERR("Invalid state for finishRetract: state=%d, phase=%d", static_cast<int>(mState.load()),
                static_cast<int>(mRetractState.phase));
        mRetractState.phase = HomingPhase::IDLE;
        mState = State::IDLE;
        return;
    }

    mRetractState.phase = HomingPhase::IDLE;
    const auto position = mPosSensor.getPosition();
    if (!position.has_value())
    {
        LOG_DBG("Position sensor not calibrated, starting calibration");
        mCalState = {};
        mState = State::CAL_SENSOR;
        k_work_reschedule_for_queue(&mWorkQueue, &mCalSensorTask.work, K_NO_WAIT);
    }
    else if (position.value() > POSITION_TOLERANCE)
    {
        if (mRetractState.retries >= MAX_RETRACT_RETRIES)
        {
            LOG_ERR("Sensor position %.2f still not retracted after %u retries; aborting",
                    static_cast<double>(position.value()), mRetractState.retries);
            mMotor.clearPosition();
            mState = State::IDLE;
            return;
        }
        mRetractState.retries++;
        LOG_WRN("Sensor position %.2f is not fully retracted (retry %u); retrying retract",
                static_cast<double>(position.value()), mRetractState.retries);
        k_work_reschedule_for_queue(&mWorkQueue, &mRetractTask.work, K_NO_WAIT);
    }
    else
    {
        LOG_DBG("Retract completed");
        mState = State::IDLE;
    }
}

bool InsuBoxDevice::isCalibrationStalled(int posIndex, const PosSensorReading &reading)
{
    constexpr int CAL_FLAT_MIN_POS = 5;
    constexpr float CAL_FLAT_THRESHOLD = 8.0f; // 0.8 Gauss in 0.1 G scaled units
    constexpr uint8_t CAL_FLAT_LIMIT = 4;

    if (posIndex < 0 || posIndex > CONFIG_IB_PUMP_RESERVOIR_VOLUME)
    {
        LOG_ERR("Calibration position index out of bounds: %d", posIndex);
        return true;
    }

    bool stalled = false;
    if (mCalState.lastReading.has_value() && posIndex >= CAL_FLAT_MIN_POS)
    {
        const float delta = PosSensorMath::sensorDistance(reading, *mCalState.lastReading);
        if (delta < CAL_FLAT_THRESHOLD)
        {
            mCalState.flatCount++;
            LOG_WRN("Calibration flat reading #%u at pos %d (delta %.1f)", mCalState.flatCount, posIndex,
                    static_cast<double>(delta));
            stalled = (mCalState.flatCount >= CAL_FLAT_LIMIT);
        }
        else
        {
            mCalState.flatCount = 0;
        }
    }
    mCalState.lastReading = reading;
    return stalled;
}

void InsuBoxDevice::calSensorTask()
{
    LOG_DBG("Calibrate sensor work");

    if (mState != State::CAL_SENSOR)
    {
        LOG_ERR("Invalid state for calibration task: %d", static_cast<int>(mState.load()));
        return;
    }

    const auto position = mMotor.getPosition();
    if (!position.has_value())
    {
        LOG_ERR("Failed to get position from motor, cannot calibrate");
        mState = State::IDLE;
        return;
    }

    const int posIndex = static_cast<int>(std::lround(position.value()));
    if (posIndex < 0 || posIndex > CONFIG_IB_PUMP_RESERVOIR_VOLUME)
    {
        LOG_ERR("Calibration position index out of bounds: %d", posIndex);
        mState = State::IDLE;
        return;
    }

    k_sleep(K_MSEC(100)); // Wait for motor to stabilize
    const auto reading = mPosSensor.readRawValues();
    if (!reading.has_value() || isCalibrationStalled(posIndex, *reading))
    {
        LOG_ERR("Plunger stalled or sensor failed during calibration at pos %d; aborting", posIndex);
        mState = State::IDLE;
        return;
    }

    if (!mPosSensor.storePositionToLUT(posIndex, *reading))
    {
        LOG_ERR("Failed to store position to LUT");
        mState = State::IDLE;
        return;
    }

    constexpr int SPEED = 90;  // Speed for calibration
    constexpr int POWER = 100; // Power for calibration

    if (posIndex >= CONFIG_IB_PUMP_RESERVOIR_VOLUME)
    {
        LOG_DBG("Reached maximum position, calibration complete");
        mRetractState = {};
        mState = State::RETRACTING;
        k_work_reschedule_for_queue(&mWorkQueue, &mRetractTask.work, K_NO_WAIT);
        return;
    }

    const int err = mMotor.moveToPosition(static_cast<float>(posIndex + 1), SPEED, POWER);
    if (err != 0)
    {
        LOG_ERR("Failed to move during calibration: %d", err);
        mState = State::IDLE;
    }
}

void InsuBoxDevice::primeTask()
{
    // For now we only feel the plunger, and either need to manually prime the tube or deliver boli
    LOG_DBG("Prime work");

    auto currentMotorposition = mMotor.getPosition();
    auto currentSensorPosition = mPosSensor.getPosition();
    constexpr float POSITION_TOLERANCE = 4.0f;

    float posDiff = currentMotorposition.value_or(0.0f) - currentSensorPosition.value_or(0.0f);
    if (posDiff > POSITION_TOLERANCE)
    {
        // Assume plunger hit the reservoir end
        LOG_WRN("Plunger position difference too high: %.2f > %.2f, updating motor position to sensor position",
                static_cast<double>(posDiff), static_cast<double>(POSITION_TOLERANCE));

        k_sleep(K_SECONDS(5)); // Wait for any movement to settle
        currentSensorPosition = mPosSensor.getPosition();
        if (currentSensorPosition.has_value())
        {
            mMotor.setPosition(currentSensorPosition.value());
        }
        mState = State::IDLE;
        return;
    }
    if (posDiff < -POSITION_TOLERANCE)
    {
        // Reset motor position to sensor and continue priming
        LOG_WRN("Plunger position difference negative: %.2f < %.2f, updating motor position to sensor position",
                static_cast<double>(posDiff), static_cast<double>(POSITION_TOLERANCE));
        mMotor.setPosition(currentSensorPosition.value());
    }

    constexpr int SPEED = 97;
    constexpr uint8_t POWER = 100;
    int err = mMotor.deliver(1.0f, SPEED, POWER);
    if (err)
    {
        LOG_ERR("Failed to deliver during priming: %d", err);
        mState = State::IDLE;
        return;
    }
}

void InsuBoxDevice::sendBolusProgressUpdate()
{
    LOG_DBG("Sending bolus progress update");
    struct timespec currentTime;
    clock_gettime(CLOCK_REALTIME, &currentTime);
    BolusProgressUpdate progress = {
        .requestedAmount = mBolusTask.requestedBolus,
        .requestedTimestamp = mBolusTask.requestedTimestamp,
        .deliveredAmount = mBolusTask.deliveredBolus,
        .deliveredTimestamp = currentTime.tv_sec,
        .completed = mBolusTask.completed,
    };
    mPumpDeviceCallback.bolusProgressUpdate(progress);
}

struct k_work_q &InsuBoxDevice::initWorkQueue()
{
    k_work_queue_init(&mWorkQueue);
    static const struct k_work_queue_config workqConfig = {
        .name = "pump_workq",
        .no_yield = false,
        .essential = true,
    };
    k_work_queue_start(&mWorkQueue, mWorkQueueBuffer, K_THREAD_STACK_SIZEOF(mWorkQueueBuffer),
                       CONFIG_IB_PUMP_INSUBOX_WORKQ_PRIORITY, &workqConfig);
    return mWorkQueue;
}

Motor &InsuBoxDevice::createMotorInstance(IMotorCallback &callback, struct k_work_q &workQueue)
{
    static Motor motor(callback, workQueue);
    return motor;
}

PosSensor &InsuBoxDevice::createPosSensorInstance()
{
    static PosSensor posSensor;
    return posSensor;
}

#ifdef CONFIG_IB_PUMP_INSUBOX_MOTOR_SHELL
InsuBoxDevice *InsuBoxDevice::getInstance()
{
    return sInstance.load(std::memory_order_acquire);
}

const char *InsuBoxDevice::getStateName() const
{
    switch (mState.load(std::memory_order_acquire))
    {
    case State::IDLE:
        return "IDLE";
    case State::DELIVERING_BOLUS:
        return "DELIVERING_BOLUS";
    case State::RETRACTING:
        return "RETRACTING";
    case State::PRIMING:
        return "PRIMING";
    case State::CAL_SENSOR:
        return "CAL_SENSOR";
    case State::MANUAL_MOTOR:
        return "MANUAL_MOTOR";
    default:
        return "UNKNOWN";
    }
}

std::optional<float> InsuBoxDevice::getMotorPosition() const
{
    return mMotor.getPosition();
}

int InsuBoxDevice::manualMotorDeliver(float units, uint8_t speed, uint8_t powerPct)
{
    if (!std::isfinite(units) || units <= 0.0f)
    {
        LOG_ERR("Invalid manual deliver units");
        return -EINVAL;
    }

    if (!tryAcquireState(State::MANUAL_MOTOR))
    {
        LOG_ERR("Cannot start manual motor deliver while state is %s", getStateName());
        return -EBUSY;
    }

    const int err = mMotor.deliver(units, speed, powerPct);
    if (err != 0)
    {
        mState.store(State::IDLE, std::memory_order_release);
    }
    return err;
}

int InsuBoxDevice::manualMotorMove(float targetUnits, uint8_t speed, uint8_t powerPct)
{
    if (!std::isfinite(targetUnits))
    {
        LOG_ERR("Invalid manual target position");
        return -EINVAL;
    }

    if (!tryAcquireState(State::MANUAL_MOTOR))
    {
        LOG_ERR("Cannot start manual motor move while state is %s", getStateName());
        return -EBUSY;
    }

    const int err = mMotor.moveToPosition(targetUnits, speed, powerPct);
    if (err != 0)
    {
        mState.store(State::IDLE, std::memory_order_release);
    }
    return err;
}

int InsuBoxDevice::manualMotorSetPosition(float position)
{
    if (!std::isfinite(position))
    {
        LOG_ERR("Invalid manual motor position");
        return -EINVAL;
    }

    if (!tryAcquireState(State::MANUAL_MOTOR))
    {
        LOG_ERR("Cannot set motor position while state is %s", getStateName());
        return -EBUSY;
    }

    const int err = mMotor.setPosition(position);
    mState.store(State::IDLE, std::memory_order_release);
    return err;
}

int InsuBoxDevice::manualMotorClearPosition()
{
    if (!tryAcquireState(State::MANUAL_MOTOR))
    {
        LOG_ERR("Cannot clear motor position while state is %s", getStateName());
        return -EBUSY;
    }

    mMotor.clearPosition();
    const bool stillSet = mMotor.getPosition().has_value();
    mState.store(State::IDLE, std::memory_order_release);
    if (stillSet)
    {
        LOG_ERR("Motor position remained set after clearPosition");
        return -EIO;
    }
    return 0;
}

void InsuBoxDevice::manualMotorStop()
{
    const State current = mState.load(std::memory_order_acquire);
    if (current == State::DELIVERING_BOLUS)
    {
        onStopBolusRequest();
        return;
    }
    mMotor.stop();
}
#endif // CONFIG_IB_PUMP_INSUBOX_MOTOR_SHELL
