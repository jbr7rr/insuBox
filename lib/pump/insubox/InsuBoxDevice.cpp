#include <pump/insubox/InsuBoxDevice.h>

#ifdef CONFIG_IB_PUMP_INSUBOX
#include "buzzer/Buzzer.h"
#include "buzzer/Tunes.h"
#endif
#ifdef CONFIG_IB_PUMP_INSUBOX
#include <pump/insubox/posSensor/PosSensor.h>
#endif
#include <zephyr/kernel.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>

#define LOG_LEVEL LOG_LEVEL_DBG
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_insubox_pump_device);

namespace
{
    constexpr uint16_t KNOWN_POS_MAX_HOMING_STEPS = 25;
    constexpr float HOMING_STEP_UNITS = 2.0f;
    constexpr uint16_t UNKNOWN_POS_MAX_HOMING_STEPS =
        static_cast<uint16_t>((CONFIG_IB_PUMP_RESERVOIR_VOLUME / static_cast<int>(HOMING_STEP_UNITS)) + 10);

    constexpr float PRIME_STEP_UNITS = 1.0f;
    constexpr uint8_t PRIME_SPEED = 90U;
    constexpr uint8_t PRIME_POWER = 60U;
    constexpr float PRIME_STALL_THRESHOLD = 12.0f; // 1.2 Gauss in 0.1 G scaled units
    constexpr uint8_t PRIME_STALL_CONSECUTIVE = 2U;
    constexpr int32_t PRIME_STEP_SETTLE_MS = 50;
    constexpr int32_t PRIME_SETTLE_TIME_MS = 1000;
    constexpr uint16_t MAX_PRIME_STEPS = static_cast<uint16_t>(CONFIG_IB_PUMP_RESERVOIR_VOLUME);
    constexpr float MAX_ENDPLAY_COMP_UNITS = 0.5f;
    constexpr char SETTINGS_ENDPLAY_SUB_KEY[] = "ibp";
    constexpr char SETTINGS_ENDPLAY_KEY[] = "epRem";
    constexpr char SETTINGS_ENDPLAY_FULL_KEY[] = "ibp/epRem";

#ifdef CONFIG_IB_PUMP_INSUBOX
    K_THREAD_STACK_DEFINE(sPumpWorkqStack, CONFIG_IB_PUMP_INSUBOX_WORKQ_STACK_SIZE);
#endif
} // namespace

#ifdef CONFIG_IB_PUMP_INSUBOX_MOTOR_SHELL
std::atomic<InsuBoxDevice *> InsuBoxDevice::sInstance = nullptr;
#endif

#ifdef CONFIG_IB_PUMP_INSUBOX
InsuBoxDevice::InsuBoxDevice(IPumpDeviceCallback &pumpDeviceCallback)
    : mWorkQueue(createWorkQueue()), mOwnsWorkQueue(true), mPumpDeviceCallback(pumpDeviceCallback),
      mMotor(*this, mWorkQueue), mPosSensor(createPosSensorInstance())
{
    initCommon();
}
#endif

InsuBoxDevice::InsuBoxDevice(IPumpDeviceCallback &pumpDeviceCallback, IStepperDriver &driver, IStepTimer &timer,
                             IPosSensor &posSensor, struct k_work_q &workQueue)
    : mWorkQueue(workQueue), mOwnsWorkQueue(false), mPumpDeviceCallback(pumpDeviceCallback),
      mMotor(*this, driver, timer, mWorkQueue), mPosSensor(posSensor)
{
    initCommon();
}

void InsuBoxDevice::initCommon()
{
    LOG_DBG("InsuBoxDevice constructor");

#ifdef CONFIG_IB_PUMP_INSUBOX_MOTOR_SHELL
    sInstance.store(this, std::memory_order_release);
#endif

    mEndPlayCompUnits = static_cast<float>(CONFIG_IB_PUMP_INSUBOX_ENDPLAY_COMP_MILLI_UNITS) / 1000.0f;
    if (mEndPlayCompUnits < 0.0f || mEndPlayCompUnits > MAX_ENDPLAY_COMP_UNITS ||
        (mEndPlayCompUnits > 0.0f && mMotor.quantizesToZeroSteps(mEndPlayCompUnits)))
    {
        LOG_WRN("Ignoring out-of-range or sub-step end-play compensation %.4f U; defaulting to 0",
                static_cast<double>(mEndPlayCompUnits));
        mEndPlayCompUnits = 0.0f;
    }

    settings_subsys_init();
    (void)settings_load_subtree_direct(
        SETTINGS_ENDPLAY_SUB_KEY,
        [](const char *key, size_t len, settings_read_cb readCb, void *cbArg, void *param) {
            return static_cast<InsuBoxDevice *>(param)->loadEndPlayCb(key, len, readCb, cbArg);
        },
        this);

    mBolusTask.device = this;
    mBolusTask.completed = true;
    mBolusTask.stopRequested.store(false, std::memory_order_release);
    mBolusTask.takingUpEndPlay = false;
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
    exitPrimeToIdle(false, false);
    mMotor.stop();
    struct k_work_sync sync = {};
    (void)k_work_cancel_delayable_sync(&mBolusTask.work, &sync);
    (void)k_work_cancel_delayable_sync(&mRetractTask.work, &sync);
    (void)k_work_cancel_delayable_sync(&mCalSensorTask.work, &sync);
    (void)k_work_cancel_delayable_sync(&mPrimeTask.work, &sync);
    if (mOwnsWorkQueue)
    {
        // Drain pending work without plugging the process-lifetime static queue.
        (void)k_work_queue_drain(&mWorkQueue, false);
    }
}

bool InsuBoxDevice::tryAcquireState(State newState, bool *wasRetracted)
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
    // Every motion starts here, so the plunger is no longer known to be at the bottom stop.
    const bool retracted = mRetracted.exchange(false, std::memory_order_acq_rel);
    if (wasRetracted != nullptr)
    {
        *wasRetracted = retracted;
    }
    return true;
}

void InsuBoxDevice::init()
{
    LOG_DBG("InsuBoxDevice init");
    sendPumpStatusUpdate(OperationalState::STANDBY, std::nullopt, true);
}

void InsuBoxDevice::onBolusRequest(float amount, time_t timestamp, uint32_t deliveryId)
{
    LOG_DBG("Bolus request: %.2f units at %lld", static_cast<double>(amount), timestamp);
    if (!mPosSensor.isCalibrated())
    {
        LOG_ERR("Position sensor not calibrated; blocking bolus request");
        BolusProgressUpdate aborted{};
        aborted.requestedAmount = amount;
        aborted.requestedTimestamp = timestamp;
        aborted.completed = true;
        mPumpDeviceCallback.bolusProgressUpdate(aborted);
        sendPumpStatusUpdate(OperationalState::STANDBY, false, false);
        return;
    }
    k_spinlock_key_t key = k_spin_lock(&mCancelLock);
    const bool acquired = tryAcquireState(State::DELIVERING_BOLUS);
    if (acquired)
    {
        mBolusTask.deliveryId = deliveryId;
        mBolusTask.stopRequested.store(false, std::memory_order_release);
    }
    k_spin_unlock(&mCancelLock, key);
    if (!acquired)
    {
        LOG_ERR("Cannot handle bolus request, device is busy");
        BolusProgressUpdate aborted{};
        aborted.requestedAmount = amount;
        aborted.requestedTimestamp = timestamp;
        aborted.completed = true;
        mPumpDeviceCallback.bolusProgressUpdate(aborted);
        return;
    }

    mBolusTask.requestedBolus = amount;
    mBolusTask.requestedTimestamp = timestamp;
    mBolusTask.deliveredBolus = 0.0f;
    mBolusTask.completed = false;
    mBolusTask.takingUpEndPlay = false;
    k_work_reschedule_for_queue(&mWorkQueue, &mBolusTask.work, K_NO_WAIT);
}

void InsuBoxDevice::onStopBolusRequest()
{
    // Count first, so a retract or calibration that is being requested right now still sees this Stop.
    mStopSequence.fetch_add(1U, std::memory_order_acq_rel);
    const State current = mState.load(std::memory_order_acquire);
    if (current == State::PRIMING)
    {
        requestStopPrime();
        return;
    }

    if (current == State::DELIVERING_BOLUS)
    {
        LOG_DBG("Stop bolus");
        mBolusTask.stopRequested.store(true, std::memory_order_release);
    }
    else if (current == State::CAL_SENSOR || current == State::RETRACTING)
    {
        LOG_INF("Stop requested in state %s", getStateName());
    }
    else if (current == State::IDLE)
    {
        LOG_DBG("Stop request ignored in state %s", getStateName());
        return;
    }
    else
    {
        LOG_INF("Stopping motor in state %s", getStateName());
    }

    mMotor.stop();
}

void InsuBoxDevice::onCancelDelivery(uint32_t deliveryId)
{
    k_spinlock_key_t key = k_spin_lock(&mCancelLock);
    if (mState.load(std::memory_order_acquire) == State::DELIVERING_BOLUS && mBolusTask.deliveryId == deliveryId)
    {
        mBolusTask.stopRequested.store(true, std::memory_order_release);
        mMotor.stop();
    }
    k_spin_unlock(&mCancelLock, key);
}

void InsuBoxDevice::onRetractRequest()
{
    LOG_DBG("Retract request");
    const uint32_t stopBase = mStopSequence.load(std::memory_order_acquire);
    if (!tryAcquireState(State::RETRACTING))
    {
        LOG_ERR("Cannot handle retract request, device is busy");
        return;
    }
    mRetractOrCalStopBase.store(stopBase, std::memory_order_release);
    beginRetract();
}

void InsuBoxDevice::beginRetract()
{
    if (mState.load(std::memory_order_acquire) != State::RETRACTING)
    {
        LOG_ERR("Invalid state for beginRetract: %s", getStateName());
        return;
    }
    mRetractState = {}; // The stop base is kept: a closing retract inherits the calibration's base.
    const int schedErr = k_work_reschedule_for_queue(&mWorkQueue, &mRetractTask.work, K_NO_WAIT);
    if (schedErr < 0)
    {
        LOG_ERR("Failed to schedule retract: %d", schedErr);
        exitRetractOrCalToIdle();
    }
}

bool InsuBoxDevice::isRetractOrCalStopRequested() const
{
    const State current = mState.load(std::memory_order_acquire);
    if (current != State::RETRACTING && current != State::CAL_SENSOR)
    {
        return false;
    }
    return mStopSequence.load(std::memory_order_acquire) != mRetractOrCalStopBase.load(std::memory_order_acquire);
}

void InsuBoxDevice::stopMotorIfRetractOrCalStopped()
{
    if (isRetractOrCalStopRequested())
    {
        LOG_INF("Stop arrived while a %s step was being started", getStateName());
        mMotor.stop();
    }
}

void InsuBoxDevice::onCalibrateRequest()
{
    constexpr float HOME_TOLERANCE_UNITS = 0.5f;

    LOG_DBG("Calibrate request");
    const uint32_t stopBase = mStopSequence.load(std::memory_order_acquire);
    bool wasRetracted = false;
    if (!tryAcquireState(State::CAL_SENSOR, &wasRetracted))
    {
        LOG_ERR("Cannot start calibration, device is busy (%s)", getStateName());
        mPumpDeviceCallback.calibrationFinished(CalibrationResult::NOT_READY);
        return;
    }

    const std::optional<float> motorPos = mMotor.getPosition();
    if (!wasRetracted || !motorPos.has_value() || std::fabs(*motorPos) > HOME_TOLERANCE_UNITS)
    {
        LOG_ERR("Calibration refused: plunger is not retracted");
        mState.store(State::IDLE, std::memory_order_release);
        sendPumpStatusUpdate(OperationalState::STANDBY, false, false);
        mPumpDeviceCallback.calibrationFinished(CalibrationResult::NOT_READY);
        return;
    }

    if (!mPosSensor.beginCalibration())
    {
        // Without the durable sweep marker, a failed sweep could leave a rejected LUT that loads after a reboot.
        LOG_ERR("Calibration refused: cannot save the sweep marker");
        mRetracted.store(true, std::memory_order_release); // Nothing moved
        mState.store(State::IDLE, std::memory_order_release);
        sendPumpStatusUpdate(OperationalState::STANDBY, false, false);
        mPumpDeviceCallback.calibrationFinished(CalibrationResult::STORAGE_FAULT);
        return;
    }

    mRetractOrCalStopBase.store(stopBase, std::memory_order_release);
    resetCalState();
    LOG_INF("Calibration sweep started (saved LUT %s)", mPosSensor.isCalibrated() ? "kept until pass" : "none");
    const int schedErr = k_work_reschedule_for_queue(&mWorkQueue, &mCalSensorTask.work, K_MSEC(100));
    if (schedErr < 0)
    {
        LOG_ERR("Failed to schedule calibration task: %d", schedErr);
        finishCalibration(CalibrationResult::MOTOR_FAULT);
    }
}

void InsuBoxDevice::onPrimeRequest()
{
    LOG_DBG("Prime request");
    k_spinlock_key_t key = k_spin_lock(&mPrimeLock);
    if (!tryAcquireState(State::PRIMING))
    {
        k_spin_unlock(&mPrimeLock, key);
        LOG_ERR("Cannot handle prime request, device is busy");
        return;
    }
    mPrimeState.phase = PrimePhase::ADVANCING;
    mPrimeState.stepsTaken = 0;
    mPrimeState.stallCount = 0;
    mPrimeState.stalled = false;
    mPrimeState.lastReading = std::nullopt;
    mPrimeState.stopRequested.store(false, std::memory_order_release);
    k_spin_unlock(&mPrimeLock, key);

    const int schedErr = k_work_reschedule_for_queue(&mWorkQueue, &mPrimeTask.work, K_NO_WAIT);
    if (schedErr < 0)
    {
        LOG_ERR("Failed to schedule prime task: %d", schedErr);
        exitPrimeToIdle();
    }
}

void InsuBoxDevice::playAudioTone(AudioTone tone)
{
#ifdef CONFIG_IB_PUMP_INSUBOX
    static Buzzer buzzer;
    switch (tone)
    {
    case AudioTone::CRITICAL_ALARM:
        buzzer.playTune(hmiTuneError, 1.0f);
        break;
    case AudioTone::WARNING_ALARM:
        buzzer.playTune(hmiTuneWarning, 0.8f);
        break;
    case AudioTone::HMI_WELCOME:
        buzzer.playTune(hmiTuneWelcome, 1.0f);
        break;
    case AudioTone::HMI_KEY_CLICK:
        buzzer.playTune(hmiTuneKeyClick, 0.6f);
        break;
    case AudioTone::HMI_CONFIRM:
        buzzer.playTune(hmiTuneKeyRequest, 0.6f);
        break;
    case AudioTone::HMI_SUCCESS:
        buzzer.playTune(hmiTuneSuccess, 0.6f);
        break;
    case AudioTone::NONE:
    default:
        buzzer.stop();
        break;
    }
#else
    (void)tone;
#endif
}

void InsuBoxDevice::stopAudioTone()
{
#ifdef CONFIG_IB_PUMP_INSUBOX
    playAudioTone(AudioTone::NONE);
#endif
}

MagneticCheckResult InsuBoxDevice::checkMagneticField()
{
    if (mState.load(std::memory_order_acquire) != State::IDLE || !mPosSensor.isCalibrated())
    {
        return MagneticCheckResult::UNAVAILABLE;
    }

    const auto estimate = mPosSensor.estimatePosition();
    if (!estimate.has_value() || estimate->magneticAnomaly)
    {
        return MagneticCheckResult::ANOMALY;
    }

    const auto motorPos = mMotor.getPosition();
    if (!motorPos.has_value() || !std::isfinite(*motorPos))
    {
        return MagneticCheckResult::UNAVAILABLE;
    }

    if (std::fabs(*motorPos - estimate->positionUnits) > OCCLUSION_TOLERANCE_UNITS)
    {
        return MagneticCheckResult::POSITION_MISMATCH;
    }

    return MagneticCheckResult::OK;
}

std::optional<float> InsuBoxDevice::readTrustedReservoirLevel()
{
    if (mState.load(std::memory_order_acquire) != State::IDLE || !mPosSensor.isCalibrated())
    {
        return std::nullopt;
    }

    const auto estimate = mPosSensor.estimatePosition();
    if (!estimate.has_value() || estimate->magneticAnomaly || !std::isfinite(estimate->positionUnits))
    {
        return std::nullopt;
    }

    const float maxVol = static_cast<float>(CONFIG_IB_PUMP_RESERVOIR_VOLUME);
    return std::clamp(maxVol - estimate->positionUnits, 0.0f, maxVol);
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
        if (mBolusTask.takingUpEndPlay)
        {
            mBolusTask.takingUpEndPlay = false;
            consumeEndPlayTakeUp(delivered);
        }
        else
        {
            mBolusTask.deliveredBolus += delivered;
        }
        mBolusTask.completed = (stopped || error || mBolusTask.stopRequested.load(std::memory_order_acquire));
        k_work_reschedule_for_queue(&mWorkQueue, &mBolusTask.work, K_NO_WAIT);
        if (error)
        {
            mPumpDeviceCallback.hardwareFaultDetected(AnnunciationType::MECHANICAL_ISSUE);
        }
    }
    else if (mState == State::PRIMING)
    {
        consumeEndPlayTakeUp(delivered);
        if (error)
        {
            LOG_ERR("Motor error during priming, returning to IDLE");
            exitPrimeToIdle();
            mPumpDeviceCallback.hardwareFaultDetected(AnnunciationType::MECHANICAL_ISSUE);
        }
        else if (stopped || mPrimeState.stopRequested.load(std::memory_order_acquire))
        {
            startPrimeSettle();
        }
        else
        {
            const int schedErr =
                k_work_reschedule_for_queue(&mWorkQueue, &mPrimeTask.work, K_MSEC(PRIME_STEP_SETTLE_MS));
            if (schedErr < 0)
            {
                LOG_ERR("Failed to schedule next prime step: %d", schedErr);
                exitPrimeToIdle();
            }
        }
    }
    else if (mState == State::CAL_SENSOR && (error || stopped))
    {
        consumeEndPlayTakeUp(delivered);
        LOG_ERR("Motor %s during calibration", error ? "error" : "stopped");
        finishCalibration(error ? CalibrationResult::MOTOR_FAULT : CalibrationResult::ABORTED);
    }
    else if (error || stopped)
    {
        LOG_ERR("Motor %s in state %d, returning to IDLE", error ? "error" : "stopped",
                static_cast<int>(mState.load()));
        const bool clearPos = (mState == State::RETRACTING && (mRetractState.phase == HomingPhase::SEEK_STOP ||
                                                               mRetractState.phase == HomingPhase::BACKOFF));
        exitRetractOrCalToIdle(clearPos);
    }
    else if (mState == State::RETRACTING)
    {
        const k_timeout_t delay = (mRetractState.phase == HomingPhase::SEEK_STOP) ? K_MSEC(50) : K_NO_WAIT;
        k_work_reschedule_for_queue(&mWorkQueue, &mRetractTask.work, delay);
    }
    else if (mState == State::CAL_SENSOR)
    {
        consumeEndPlayTakeUp(delivered);
        k_work_reschedule_for_queue(&mWorkQueue, &mCalSensorTask.work, K_MSEC(100));
    }
    else
    {
        LOG_ERR("Whoops motor completed in unexpected state: %d", static_cast<int>(mState.load()));
        return;
    }
}

bool InsuBoxDevice::checkBolusPlungerHealth(float motorPos)
{
    const auto estimate = mPosSensor.estimatePosition();
    if (!estimate.has_value())
    {
        LOG_ERR("Missing sensor position during bolus; aborting");
        mState = State::IDLE;
        mBolusTask.completed = true;
        mPumpDeviceCallback.hardwareFaultDetected(AnnunciationType::MECHANICAL_ISSUE);
        sendBolusProgressUpdate();
        sendPumpStatusUpdate(OperationalState::STANDBY);
        return false;
    }

    if (estimate->magneticAnomaly)
    {
        LOG_ERR("Magnetic anomaly during bolus (pos=%.2f U, residual=%.3f); halting delivery",
                static_cast<double>(estimate->positionUnits), static_cast<double>(estimate->featureResidual));
        mState = State::IDLE;
        mBolusTask.completed = true;
        mPumpDeviceCallback.hardwareFaultDetected(AnnunciationType::MAGNETIC_FAULT);
        sendBolusProgressUpdate();
        sendPumpStatusUpdate(OperationalState::STANDBY);
        return false;
    }

    const float lagUnits = motorPos - estimate->positionUnits;
    const float posDiff = std::fabs(lagUnits);
    if (posDiff > mMaxPlungerDifference)
    {
        LOG_WRN("Max plunger difference exceeded: %.2f > %.2f", static_cast<double>(posDiff),
                static_cast<double>(mMaxPlungerDifference));
        mMaxPlungerDifference = posDiff;
    }
    LOG_WRN("Motor pos: %.2f, sensor pos %.3f, diff: %.3f", static_cast<double>(motorPos),
            static_cast<double>(estimate->positionUnits), static_cast<double>(posDiff));

    if (posDiff > OCCLUSION_TOLERANCE_UNITS)
    {
        const AnnunciationType fault = (lagUnits > OCCLUSION_TOLERANCE_UNITS) ? AnnunciationType::OCCLUSION_DETECTED
                                                                              : AnnunciationType::MECHANICAL_ISSUE;
        LOG_ERR("Motor position %.2f does not match sensor position %.2f (fault=0x%04x); aborting bolus",
                static_cast<double>(motorPos), static_cast<double>(estimate->positionUnits),
                static_cast<unsigned>(fault));
        mState = State::IDLE;
        mBolusTask.completed = true;
        mPumpDeviceCallback.hardwareFaultDetected(fault);
        sendBolusProgressUpdate();
        sendPumpStatusUpdate(OperationalState::STANDBY);
        return false;
    }

    return true;
}

void InsuBoxDevice::bolusTask()
{
    LOG_DBG("Bolus work");

    if (!mPosSensor.isCalibrated())
    {
        LOG_ERR("Position sensor not calibrated; aborting bolus");
        mState = State::IDLE;
        mBolusTask.completed = true;
        sendBolusProgressUpdate();
        sendPumpStatusUpdate(OperationalState::STANDBY, false, false);
        return;
    }

    const auto currentMotorposition = mMotor.getPosition();
    if (!currentMotorposition.has_value())
    {
        LOG_ERR("Missing motor position during bolus; aborting");
        mState = State::IDLE;
        mBolusTask.completed = true;
        sendBolusProgressUpdate();
        sendPumpStatusUpdate(OperationalState::STANDBY);
        return;
    }

    if (!checkBolusPlungerHealth(currentMotorposition.value()))
    {
        return;
    }

    // Check if bolus is completed or cancelled
    float remainingBolus = mBolusTask.requestedBolus - mBolusTask.deliveredBolus;
    if (mBolusTask.completed || mBolusTask.stopRequested.load(std::memory_order_acquire) || remainingBolus <= 0.01f)
    {
        LOG_DBG("Bolus completed");
        LOG_WRN("Max plunger difference: %.2f", static_cast<double>(mMaxPlungerDifference));

        mState = State::IDLE;
        mBolusTask.completed = true;
        sendBolusProgressUpdate();
        sendPumpStatusUpdate(OperationalState::READY);
        return;
    }

    constexpr int BOLUS_SPEED = 5;
    constexpr uint8_t BOLUS_POWER = 70;
    constexpr float BOLUS_DELIVERY_STEP = 0.25f;

    if (mRemainingEndPlayUnits > 0.0f)
    {
        if (mEndPlayCompUnits <= 0.0f || mMotor.quantizesToZeroSteps(mRemainingEndPlayUnits))
        {
            mRemainingEndPlayUnits = 0.0f;
            persistRemainingEndPlay();
        }
        else
        {
            mBolusTask.takingUpEndPlay = true;
            const int takeUpErr = mMotor.deliver(mRemainingEndPlayUnits, BOLUS_SPEED, BOLUS_POWER);
            if (takeUpErr != 0)
            {
                LOG_ERR("Failed to take up gearbox end-play: %d", takeUpErr);
                mBolusTask.takingUpEndPlay = false;
                mState = State::IDLE;
                mBolusTask.completed = true;
                sendBolusProgressUpdate();
            }
            else if (mBolusTask.stopRequested.load(std::memory_order_acquire))
            {
                mMotor.stop();
            }
            return;
        }
    }

    const float maxTravelUnits =
        mMotor.floorAlignedUnits(static_cast<float>(CONFIG_IB_PUMP_RESERVOIR_VOLUME) - currentMotorposition.value());
    float bolusToDeliver = (remainingBolus > BOLUS_DELIVERY_STEP) ? BOLUS_DELIVERY_STEP : remainingBolus;
    if (bolusToDeliver > maxTravelUnits)
    {
        bolusToDeliver = maxTravelUnits;
    }
    if (bolusToDeliver <= 0.0f || mMotor.quantizesToZeroSteps(bolusToDeliver))
    {
        LOG_WRN("Motor reached reservoir travel limit (pos=%.2f / %d U); stopping bolus",
                static_cast<double>(currentMotorposition.value()), CONFIG_IB_PUMP_RESERVOIR_VOLUME);
        mState = State::IDLE;
        mBolusTask.completed = true;
        sendBolusProgressUpdate();
        sendPumpStatusUpdate(OperationalState::STANDBY);
        return;
    }
    int err = mMotor.deliver(bolusToDeliver, BOLUS_SPEED, BOLUS_POWER);
    if (err)
    {
        LOG_ERR("Failed to deliver bolus: %d", err);
        mState = State::IDLE;
        mBolusTask.completed = true;
    }
    else if (mBolusTask.stopRequested.load(std::memory_order_acquire))
    {
        mMotor.stop();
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

    if (isRetractOrCalStopRequested())
    {
        // Homing re-references the motor position, so it is only trusted before homing starts.
        const bool clearPos =
            (mRetractState.phase == HomingPhase::SEEK_STOP || mRetractState.phase == HomingPhase::BACKOFF);
        LOG_WRN("Retract stopped by user (phase %d)", static_cast<int>(mRetractState.phase));
        exitRetractOrCalToIdle(clearPos);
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
        k_work_reschedule_for_queue(&mWorkQueue, &mRetractTask.work, K_MSEC(50));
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
        exitRetractOrCalToIdle();
        return;
    }

    finishRetract();
}

void InsuBoxDevice::startRetract()
{
    constexpr float SLOW_RETRACT_POSITION = 10.0f;
    constexpr int FAST_RETRACT_SPEED = 100;
    constexpr uint8_t FAST_RETRACT_POWER = 75;

    if (mState != State::RETRACTING || mRetractState.phase != HomingPhase::IDLE)
    {
        LOG_ERR("Invalid state for startRetract: state=%d, phase=%d", static_cast<int>(mState.load()),
                static_cast<int>(mRetractState.phase));
        exitRetractOrCalToIdle();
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
            exitRetractOrCalToIdle();
        }
        else
        {
            armEndPlayTakeUp();
            stopMotorIfRetractOrCalStopped();
        }
        return;
    }

    mRetractState.phase = HomingPhase::SEEK_STOP;
    mRetractState.seekSteps = 0;
    mRetractState.maxSeekSteps =
        currentPosition.has_value() ? KNOWN_POS_MAX_HOMING_STEPS : UNKNOWN_POS_MAX_HOMING_STEPS;
    mRetractState.stallCount = 0;
    mRetractState.lastReading = std::nullopt;
    k_work_reschedule_for_queue(&mWorkQueue, &mRetractTask.work, K_MSEC(50));
}

bool InsuBoxDevice::updateHomingStallCount(const PosSensorReading &reading)
{
    constexpr float HOMING_STALL_THRESHOLD = 20.0f; // 2.0 Gauss in 0.1 G scaled units

    if (mRetractState.phase != HomingPhase::SEEK_STOP)
    {
        LOG_ERR("Homing stall check outside the seek phase: %d", static_cast<int>(mRetractState.phase));
        return false;
    }
    if (mRetractState.lastReading.has_value())
    {
        const auto delta = PosSensorMath::sensorDistance(reading, *mRetractState.lastReading);
        if (!delta.has_value())
        {
            LOG_ERR("Incomparable position sensor readings during homing; aborting");
            return false;
        }
        LOG_DBG("Homing step %u: sensor delta %.1f", mRetractState.seekSteps, static_cast<double>(*delta));
        mRetractState.stallCount = (*delta < HOMING_STALL_THRESHOLD) ? (mRetractState.stallCount + 1) : 0;
    }
    mRetractState.lastReading = reading;
    return true;
}

void InsuBoxDevice::stepBottomHoming()
{
    constexpr float HOMING_BACKOFF_UNITS = 0.25f;
    constexpr uint8_t HOMING_STALL_CONSECUTIVE = 2;
    constexpr int HOMING_SPEED = 90;
    constexpr uint8_t HOMING_POWER = 60;
    constexpr uint8_t BACKOFF_POWER = 75;

    if (mState != State::RETRACTING || mRetractState.phase != HomingPhase::SEEK_STOP || mRetractState.maxSeekSteps == 0)
    {
        LOG_ERR("Invalid state for bottom homing: state=%d, phase=%d, maxSteps=%u", static_cast<int>(mState.load()),
                static_cast<int>(mRetractState.phase), mRetractState.maxSeekSteps);
        exitRetractOrCalToIdle();
        return;
    }

    const auto reading = mPosSensor.readRawValues();
    if (!reading.has_value())
    {
        LOG_ERR("Failed to read position sensors during homing");
        exitRetractOrCalToIdle(true);
        return;
    }

    if (!updateHomingStallCount(*reading))
    {
        exitRetractOrCalToIdle(true);
        return;
    }

    if (isRetractOrCalStopRequested())
    {
        // The Hall read takes time: a Stop during it must not start the next homing or backoff move.
        LOG_WRN("Retract stopped by user during homing");
        exitRetractOrCalToIdle(true);
        return;
    }

    int err = 0;
    if (mRetractState.stallCount >= HOMING_STALL_CONSECUTIVE)
    {
        LOG_INF("Bottom stop detected after %u homing steps", mRetractState.seekSteps);
        mRetractState.phase = HomingPhase::BACKOFF;
        err = mMotor.setPosition(-HOMING_BACKOFF_UNITS);
        err = (err == 0) ? mMotor.moveToPosition(0.0f, HOMING_SPEED, BACKOFF_POWER) : err;
        if (err == 0)
        {
            stopMotorIfRetractOrCalStopped();
        }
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
        if (err == 0)
        {
            armEndPlayTakeUp();
            stopMotorIfRetractOrCalStopped();
        }
    }

    if (err != 0)
    {
        LOG_ERR("Bottom homing failed: %d", err);
        exitRetractOrCalToIdle(true);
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
        exitRetractOrCalToIdle();
        return;
    }

    mRetractState.phase = HomingPhase::IDLE;
    if (!mPosSensor.isCalibrated())
    {
        // No LUT to verify against: the bottom stop was found by the homing stall check only.
        LOG_INF("Retract completed on uncalibrated unit; run Calibrate Sensor to build the LUT");
        armEndPlayTakeUp();
        exitRetractOrCalToIdle(false, true);
        return;
    }

    const auto position = mPosSensor.getPosition();
    if (!position.has_value())
    {
        LOG_ERR("Sensor read failed after homing on calibrated unit; aborting retract");
        exitRetractOrCalToIdle(true);
    }
    else if (position.value() > POSITION_TOLERANCE)
    {
        if (mRetractState.retries >= MAX_RETRACT_RETRIES)
        {
            LOG_ERR("Sensor position %.2f still not retracted after %u retries; aborting",
                    static_cast<double>(position.value()), mRetractState.retries);
            exitRetractOrCalToIdle(true);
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
        armEndPlayTakeUp();
        exitRetractOrCalToIdle(false, true);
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
        const auto delta = PosSensorMath::sensorDistance(reading, *mCalState.lastReading);
        if (!delta.has_value())
        {
            LOG_ERR("Incomparable position sensor readings during calibration at pos %d", posIndex);
            return true;
        }
        if (*delta < CAL_FLAT_THRESHOLD)
        {
            mCalState.flatCount++;
            LOG_WRN("Calibration flat reading #%u at pos %d (delta %.1f)", mCalState.flatCount, posIndex,
                    static_cast<double>(*delta));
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
    constexpr int SPEED = 95; // Speed for calibration
    constexpr int POWER = 70; // Power for calibration (~111 mA/phase, keeps PLA cool)

    if (mState != State::CAL_SENSOR)
    {
        LOG_ERR("Invalid state for calibration task: %d", static_cast<int>(mState.load()));
        return;
    }

    if (isRetractOrCalStopRequested())
    {
        finishCalibration(CalibrationResult::ABORTED);
        return;
    }

    const auto position = mMotor.getPosition();
    const int posIndex = position.has_value() ? static_cast<int>(std::lround(position.value())) : -1;
    if (posIndex < 0 || posIndex > CONFIG_IB_PUMP_RESERVOIR_VOLUME)
    {
        LOG_ERR("Motor position unknown or out of bounds during calibration: %d", posIndex);
        finishCalibration(CalibrationResult::MOTOR_FAULT);
        return;
    }

    const auto reading = mPosSensor.readRawValues();
    if (!reading.has_value())
    {
        LOG_ERR("Sensor read failed during calibration at pos %d", posIndex);
        finishCalibration(CalibrationResult::SENSOR_ERROR);
        return;
    }

    if (isCalibrationStalled(posIndex, *reading))
    {
        LOG_ERR("Plunger stalled during calibration at pos %d", posIndex);
        finishCalibration(CalibrationResult::STALLED);
        return;
    }

    if (!mPosSensor.storePositionToLUT(posIndex, *reading))
    {
        // The last sample runs the LUT self-test and saves it, so a failure there is a self-test failure.
        LOG_ERR("Failed to store calibration sample at pos %d", posIndex);
        finishCalibration((posIndex >= CONFIG_IB_PUMP_RESERVOIR_VOLUME) ? CalibrationResult::SELF_TEST_FAILED
                                                                        : CalibrationResult::SENSOR_ERROR);
        return;
    }

    reportCalibrationProgress(posIndex);
    if (posIndex >= CONFIG_IB_PUMP_RESERVOIR_VOLUME)
    {
        finishCalibration(CalibrationResult::PASSED);
        return;
    }

    const int err = mMotor.moveToPosition(static_cast<float>(posIndex + 1), SPEED, POWER);
    if (err != 0)
    {
        LOG_ERR("Failed to move during calibration: %d", err);
        finishCalibration(CalibrationResult::MOTOR_FAULT);
    }
    else
    {
        stopMotorIfRetractOrCalStopped();
    }
}

void InsuBoxDevice::resetCalState()
{
    mCalState.flatCount = 0;
    mCalState.lastReportedPct = -1;
    mCalState.lastReading = std::nullopt;
    mCalState.pendingResult = std::nullopt;
}

void InsuBoxDevice::reportCalibrationProgress(int posIndex)
{
    constexpr int REPORT_STEP_PCT = 5;

    if (posIndex < 0 || posIndex > CONFIG_IB_PUMP_RESERVOIR_VOLUME)
    {
        LOG_ERR("Calibration progress index out of bounds: %d", posIndex);
        return;
    }

    const int pct = (posIndex * 100) / CONFIG_IB_PUMP_RESERVOIR_VOLUME;
    const int bucket = pct - (pct % REPORT_STEP_PCT);
    if (bucket <= mCalState.lastReportedPct)
    {
        return;
    }
    mCalState.lastReportedPct = static_cast<int16_t>(bucket);
    mPumpDeviceCallback.calibrationProgress(static_cast<uint8_t>(bucket));
}

CalibrationResult InsuBoxDevice::invalidateLutAfter(CalibrationResult result)
{
    if (result == CalibrationResult::PASSED)
    {
        LOG_INF("Calibration passed");
        mSavedLutBlocked.store(false, std::memory_order_release);
        return result;
    }

    if (result == CalibrationResult::ABORTED && !mSavedLutBlocked.load(std::memory_order_acquire))
    {
        // A user stop is no evidence of a bad sensor: use the saved LUT again (if there is one).
        const LutRestoreResult restored = mPosSensor.restoreSavedLUT();
        if (restored == LutRestoreResult::STORAGE_ERROR)
        {
            LOG_ERR("Calibration stopped by user; saved LUT not restored because of a storage error");
            return CalibrationResult::STORAGE_FAULT;
        }
        LOG_WRN("Calibration stopped by user; saved LUT %s",
                (restored == LutRestoreResult::RESTORED) ? "restored" : "not available");
        return result;
    }

    // Fail closed: a failed sweep points to a sensor or drive problem, so the old LUT is not trusted either.
    // A LUT that a failed deletion left in storage stays blocked, also on a later stop, until a sweep passes.
    LOG_ERR("Calibration result %u; clearing calibration", static_cast<unsigned>(result));
    if (!mPosSensor.clearLUT())
    {
        LOG_ERR("Failed to delete saved LUT; blocking it until a new calibration passes");
        mSavedLutBlocked.store(true, std::memory_order_release);
        return CalibrationResult::STORAGE_FAULT;
    }
    return result;
}

void InsuBoxDevice::finishCalibration(CalibrationResult result)
{
    if (mState.load(std::memory_order_acquire) != State::CAL_SENSOR)
    {
        LOG_ERR("Invalid state for finishCalibration: %s", getStateName());
        return;
    }

    // Decide on the closing retract from the sweep result: a storage fault does not change the plunger state.
    const bool retractAfter = (result != CalibrationResult::ABORTED && result != CalibrationResult::MOTOR_FAULT);
    mCalState.pendingResult = invalidateLutAfter(result);
    if (!retractAfter)
    {
        exitRetractOrCalToIdle();
        return;
    }

    mState.store(State::RETRACTING, std::memory_order_release);
    beginRetract();
}

void InsuBoxDevice::primeTask()
{
    LOG_DBG("Prime work (phase %d)", static_cast<int>(mPrimeState.phase));

    if (mState.load(std::memory_order_acquire) != State::PRIMING)
    {
        LOG_ERR("Invalid state for prime task: %d", static_cast<int>(mState.load(std::memory_order_acquire)));
        return;
    }

    if (mPrimeState.phase == PrimePhase::ADVANCING)
    {
        stepPrime();
        return;
    }

    if (mPrimeState.phase == PrimePhase::SETTLING)
    {
        finishPrime();
        return;
    }

    LOG_ERR("Unexpected prime phase: %d", static_cast<int>(mPrimeState.phase));
    exitPrimeToIdle(true, false);
}

bool InsuBoxDevice::isPrimeStalled(const PosSensorReading &reading)
{
    if (mState.load(std::memory_order_acquire) != State::PRIMING)
    {
        LOG_ERR("Invalid state for prime stall check: %d", static_cast<int>(mState.load(std::memory_order_acquire)));
        return true;
    }

    if (!PosSensorMath::isValidReading(reading))
    {
        LOG_ERR("Sensor reading out of bounds during priming");
        return true;
    }

    bool stalled = false;
    if (mPrimeState.lastReading.has_value())
    {
        const auto delta = PosSensorMath::sensorDistance(reading, *mPrimeState.lastReading);
        if (!delta.has_value())
        {
            LOG_ERR("Incomparable position sensor readings during priming");
            return true;
        }
        LOG_DBG("Prime step %u: sensor delta %.1f", mPrimeState.stepsTaken, static_cast<double>(*delta));
        if (*delta < PRIME_STALL_THRESHOLD)
        {
            mPrimeState.stallCount++;
            LOG_WRN("Prime low sensor delta #%u at step %u (delta %.1f < %.1f)", mPrimeState.stallCount,
                    mPrimeState.stepsTaken, static_cast<double>(*delta), static_cast<double>(PRIME_STALL_THRESHOLD));
            stalled = (mPrimeState.stallCount >= PRIME_STALL_CONSECUTIVE);
        }
        else
        {
            mPrimeState.stallCount = 0;
        }
    }
    mPrimeState.lastReading = reading;
    return stalled;
}

void InsuBoxDevice::stepPrime()
{
    if (mState.load(std::memory_order_acquire) != State::PRIMING || mPrimeState.phase != PrimePhase::ADVANCING)
    {
        LOG_ERR("Invalid state for stepPrime: state=%d, phase=%d",
                static_cast<int>(mState.load(std::memory_order_acquire)), static_cast<int>(mPrimeState.phase));
        exitPrimeToIdle();
        return;
    }

    if (mPrimeState.stopRequested.load(std::memory_order_acquire))
    {
        (mPrimeState.stepsTaken > 0U) ? startPrimeSettle() : exitPrimeToIdle();
        return;
    }

    if (!mPosSensor.isCalibrated())
    {
        LOG_ERR("Position sensor not calibrated, cannot prime");
        exitPrimeToIdle();
        return;
    }

    const auto currentMotorPos = mMotor.getPosition();
    if (!currentMotorPos.has_value() || !std::isfinite(currentMotorPos.value()))
    {
        LOG_ERR("Motor position unknown, retract before priming");
        exitPrimeToIdle();
        return;
    }

    if (currentMotorPos.value() + PRIME_STEP_UNITS >= static_cast<float>(CONFIG_IB_PUMP_RESERVOIR_VOLUME) ||
        mPrimeState.stepsTaken >= MAX_PRIME_STEPS)
    {
        LOG_WRN("Prime reached upper position bound (motorPos=%.2f U, steps=%u)",
                static_cast<double>(currentMotorPos.value()), mPrimeState.stepsTaken);
        (mPrimeState.stepsTaken > 0U) ? startPrimeSettle() : exitPrimeToIdle();
        return;
    }

    const auto reading = mPosSensor.readRawValues();
    if (!reading.has_value())
    {
        LOG_ERR("Failed to read position sensors during priming; aborting");
        exitPrimeToIdle(true, false);
        return;
    }

    if (!PosSensorMath::isValidReading(*reading) || PosSensorMath::hasMagneticMagnitudeAnomaly(*reading))
    {
        LOG_ERR("Anomalous or invalid Hall reading during priming; aborting");
        exitPrimeToIdle(false, false);
        mPumpDeviceCallback.hardwareFaultDetected(AnnunciationType::MAGNETIC_FAULT);
        sendPumpStatusUpdate(OperationalState::STANDBY, false, false);
        return;
    }

    if (isPrimeStalled(*reading))
    {
        LOG_WRN("Prime stall detected after %u steps; settling and stopping", mPrimeState.stepsTaken);
        mPrimeState.stalled = true;
        startPrimeSettle();
        return;
    }

    if (mPrimeState.stopRequested.load(std::memory_order_acquire))
    {
        (mPrimeState.stepsTaken > 0U) ? startPrimeSettle() : exitPrimeToIdle();
        return;
    }

    mPrimeState.stepsTaken++;
    const int err = mMotor.deliver(PRIME_STEP_UNITS, PRIME_SPEED, PRIME_POWER);
    if (err != 0)
    {
        LOG_ERR("Failed to deliver during priming: %d", err);
        exitPrimeToIdle();
        return;
    }

    if (mPrimeState.stopRequested.load(std::memory_order_acquire))
    {
        mMotor.stop();
    }
}

void InsuBoxDevice::startPrimeSettle()
{
    if (mState.load(std::memory_order_acquire) != State::PRIMING || mPrimeState.phase != PrimePhase::ADVANCING)
    {
        LOG_ERR("Invalid state for startPrimeSettle: state=%d, phase=%d",
                static_cast<int>(mState.load(std::memory_order_acquire)), static_cast<int>(mPrimeState.phase));
        exitPrimeToIdle();
        return;
    }

    k_spinlock_key_t key = k_spin_lock(&mPrimeLock);
    mPrimeState.phase = PrimePhase::SETTLING;
    k_spin_unlock(&mPrimeLock, key);

    const int schedErr = k_work_reschedule_for_queue(&mWorkQueue, &mPrimeTask.work, K_MSEC(PRIME_SETTLE_TIME_MS));
    if (schedErr < 0)
    {
        LOG_ERR("Failed to schedule prime settle work: %d", schedErr);
        exitPrimeToIdle();
    }
}

void InsuBoxDevice::finishPrime()
{
    if (mState.load(std::memory_order_acquire) != State::PRIMING || mPrimeState.phase != PrimePhase::SETTLING)
    {
        LOG_ERR("Invalid state for finishPrime: state=%d, phase=%d",
                static_cast<int>(mState.load(std::memory_order_acquire)), static_cast<int>(mPrimeState.phase));
        exitPrimeToIdle();
        return;
    }

    const auto estimate = mPosSensor.estimatePosition();
    if (estimate.has_value() && estimate->magneticAnomaly)
    {
        LOG_ERR("Magnetic anomaly during prime settle (pos=%.2f U, residual=%.3f); aborting without motor sync",
                static_cast<double>(estimate->positionUnits), static_cast<double>(estimate->featureResidual));
        exitPrimeToIdle(false, false);
        mPumpDeviceCallback.hardwareFaultDetected(AnnunciationType::MAGNETIC_FAULT);
        sendPumpStatusUpdate(OperationalState::STANDBY, false, false);
        return;
    }

    const bool hasValidEstimate = estimate.has_value() && std::isfinite(estimate->positionUnits);
    if (!hasValidEstimate)
    {
        LOG_WRN("Unable to read settled sensor position after prime; keeping motor position and unprimed");
    }
    else if (estimate->positionUnits > 0.0f &&
             estimate->positionUnits <= static_cast<float>(CONFIG_IB_PUMP_RESERVOIR_VOLUME))
    {
        LOG_INF("Prime completed (%u steps, stalled=%d); syncing motor position to sensor %.2f U",
                mPrimeState.stepsTaken, mPrimeState.stalled ? 1 : 0, static_cast<double>(estimate->positionUnits));
        const int setErr = mMotor.setPosition(estimate->positionUnits);
        if (setErr != 0)
        {
            LOG_ERR("Failed to sync motor position after prime: %d", setErr);
        }
    }
    else
    {
        LOG_WRN("Settled sensor position %.2f U is at/below 0 U boundary; skipping motor sync",
                static_cast<double>(estimate->positionUnits));
    }

    const bool primeSucceeded =
        hasValidEstimate && !mPrimeState.stopRequested.load(std::memory_order_acquire) && mPrimeState.stalled;
    exitPrimeToIdle(true, primeSucceeded);
}

void InsuBoxDevice::requestStopPrime()
{
    bool shouldStopMotor = false;
    k_spinlock_key_t key = k_spin_lock(&mPrimeLock);
    if (mState.load(std::memory_order_acquire) == State::PRIMING && mPrimeState.phase != PrimePhase::IDLE)
    {
        mPrimeState.stopRequested.store(true, std::memory_order_release);
        shouldStopMotor = true;
    }
    k_spin_unlock(&mPrimeLock, key);

    if (shouldStopMotor)
    {
        LOG_INF("Stop requested during priming");
        mMotor.stop();
    }
}

void InsuBoxDevice::exitPrimeToIdle(bool notifyStatus, bool primeSucceeded)
{
    k_spinlock_key_t key = k_spin_lock(&mPrimeLock);
    mPrimeState.phase = PrimePhase::IDLE;
    mPrimeState.stopRequested.store(false, std::memory_order_release);
    k_spin_unlock(&mPrimeLock, key);
    mState.store(State::IDLE, std::memory_order_release);
    if (notifyStatus)
    {
        sendPumpStatusUpdate(primeSucceeded ? OperationalState::READY : OperationalState::STANDBY, primeSucceeded);
    }
}

void InsuBoxDevice::exitRetractOrCalToIdle(bool clearMotorPosition, bool retractSucceeded)
{
    const bool wasRetracting = (mState.load(std::memory_order_acquire) == State::RETRACTING);
    if (clearMotorPosition)
    {
        mMotor.clearPosition();
    }
    mRetractState.phase = HomingPhase::IDLE;
    const std::optional<CalibrationResult> calResult = mCalState.pendingResult;
    mCalState.pendingResult = std::nullopt;
    mRetracted.store(wasRetracting && retractSucceeded && !clearMotorPosition, std::memory_order_release);
    mState.store(State::IDLE, std::memory_order_release);
    const std::optional<bool> retractDone = wasRetracting ? std::optional<bool>(retractSucceeded) : std::nullopt;
    sendPumpStatusUpdate(OperationalState::STANDBY, false, false, retractDone);
    if (calResult.has_value())
    {
        mPumpDeviceCallback.calibrationFinished(*calResult);
    }
}

void InsuBoxDevice::sendPumpStatusUpdate(OperationalState opState, std::optional<bool> primed, bool querySensor,
                                         std::optional<bool> retractCompleted)
{
    std::optional<float> pos = std::nullopt;
    std::optional<bool> magneticAnomaly = std::nullopt;
    if (querySensor)
    {
        if (mPosSensor.isCalibrated())
        {
            const auto estimate = mPosSensor.estimatePosition();
            if (estimate.has_value())
            {
                if (estimate->magneticAnomaly)
                {
                    magneticAnomaly = true;
                }
                else
                {
                    pos = estimate->positionUnits;
                    magneticAnomaly = false;
                }
            }
        }
    }
    else
    {
        pos = mMotor.getPosition();
    }

    std::optional<SFloat> reservoirLevel = std::nullopt;
    if (pos.has_value() && std::isfinite(*pos))
    {
        const float maxVol = static_cast<float>(CONFIG_IB_PUMP_RESERVOIR_VOLUME);
        const float remaining = std::clamp(maxVol - *pos, 0.0f, maxVol);
        reservoirLevel = SFloat(remaining);
    }

    PumpStatus status = {
        .therapyControlState =
            (opState == OperationalState::READY) ? TherapyControlState::RUN : TherapyControlState::STOP,
        .operationalState = opState,
        .reservoirLevel = reservoirLevel,
        .reservoirAttached = true,
        .primed = primed,
        .retractCompleted = retractCompleted,
        .retracted = mRetracted.load(std::memory_order_acquire),
        .calibrated = mPosSensor.isCalibrated(),
        .magneticAnomaly = magneticAnomaly,
    };
    mPumpDeviceCallback.pumpStatusUpdate(status);
}

void InsuBoxDevice::sendBolusProgressUpdate()
{
    LOG_DBG("Sending bolus progress update");
    struct timespec currentTime;
    (void)sys_clock_gettime(SYS_CLOCK_REALTIME, &currentTime);
    BolusProgressUpdate progress = {
        .requestedAmount = mBolusTask.requestedBolus,
        .requestedTimestamp = mBolusTask.requestedTimestamp,
        .deliveredAmount = mBolusTask.deliveredBolus,
        .deliveredTimestamp = currentTime.tv_sec,
        .completed = mBolusTask.completed,
    };
    mPumpDeviceCallback.bolusProgressUpdate(progress);
}

#ifdef CONFIG_IB_PUMP_INSUBOX
struct k_work_q &InsuBoxDevice::createWorkQueue()
{
    // Process-lifetime singleton queue owned by the static Kconfig InsuBoxDevice instance.
    static struct k_work_q workQueue = {};
    static std::atomic<bool> initialized = false;
    if (!initialized.exchange(true, std::memory_order_acq_rel))
    {
        k_work_queue_init(&workQueue);
        static const struct k_work_queue_config workqConfig = {
            .name = "pump_workq",
            .no_yield = false,
            .essential = true,
        };
        k_work_queue_start(&workQueue, sPumpWorkqStack, K_THREAD_STACK_SIZEOF(sPumpWorkqStack),
                           CONFIG_IB_PUMP_INSUBOX_WORKQ_PRIORITY, &workqConfig);
    }
    else
    {
        LOG_WRN("InsuBoxDevice work queue already initialized; reusing singleton queue");
    }
    return workQueue;
}

IPosSensor &InsuBoxDevice::createPosSensorInstance()
{
    static PosSensor posSensor;
    return posSensor;
}
#endif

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

bool InsuBoxDevice::setEndPlayCompensationUnits(float units)
{
    if (!std::isfinite(units) || units < 0.0f || units > MAX_ENDPLAY_COMP_UNITS ||
        (units > 0.0f && mMotor.quantizesToZeroSteps(units)))
    {
        LOG_ERR("Invalid end-play compensation value: %.4f U (max %.2f U)", static_cast<double>(units),
                static_cast<double>(MAX_ENDPLAY_COMP_UNITS));
        return false;
    }
    mEndPlayCompUnits = units;
    if (mRemainingEndPlayUnits > mEndPlayCompUnits)
    {
        mRemainingEndPlayUnits = mEndPlayCompUnits;
        persistRemainingEndPlay();
    }
    return true;
}

void InsuBoxDevice::armEndPlayTakeUp()
{
    mRemainingEndPlayUnits =
        (mEndPlayCompUnits > 0.0f && !mMotor.quantizesToZeroSteps(mEndPlayCompUnits)) ? mEndPlayCompUnits : 0.0f;
    persistRemainingEndPlay();
}

void InsuBoxDevice::consumeEndPlayTakeUp(float forwardUnits)
{
    if (forwardUnits <= 0.0f || mRemainingEndPlayUnits <= 0.0f)
    {
        return;
    }
    mRemainingEndPlayUnits = (forwardUnits >= mRemainingEndPlayUnits) ? 0.0f : (mRemainingEndPlayUnits - forwardUnits);
    if (mRemainingEndPlayUnits > 0.0f && mMotor.quantizesToZeroSteps(mRemainingEndPlayUnits))
    {
        mRemainingEndPlayUnits = 0.0f;
    }
    persistRemainingEndPlay();
}

void InsuBoxDevice::persistRemainingEndPlay() const
{
    const int err =
        settings_save_one(SETTINGS_ENDPLAY_FULL_KEY, &mRemainingEndPlayUnits, sizeof(mRemainingEndPlayUnits));
    if (err < 0)
    {
        LOG_ERR("Failed to persist remaining end-play take-up: %d", err);
    }
}

int InsuBoxDevice::loadEndPlayCb(const char *key, size_t len, settings_read_cb readCb, void *cbArg)
{
    if (key == nullptr || readCb == nullptr)
    {
        return -EINVAL;
    }
    if (std::strcmp(key, SETTINGS_ENDPLAY_KEY) != 0)
    {
        return 0;
    }
    if (len != sizeof(mRemainingEndPlayUnits))
    {
        LOG_WRN("Ignoring end-play setting with unexpected size: %zu", len);
        return 0;
    }
    float loaded = 0.0f;
    const ssize_t readLen = readCb(cbArg, &loaded, sizeof(loaded));
    if (readLen != static_cast<ssize_t>(sizeof(loaded)) || !std::isfinite(loaded) || loaded < 0.0f ||
        loaded > MAX_ENDPLAY_COMP_UNITS)
    {
        LOG_WRN("Ignoring invalid persisted end-play value");
        return 0;
    }
    mRemainingEndPlayUnits = mMotor.quantizesToZeroSteps(loaded) ? 0.0f : loaded;
    return 0;
}

#ifdef CONFIG_IB_PUMP_INSUBOX_MOTOR_SHELL
InsuBoxDevice *InsuBoxDevice::getInstance()
{
    return sInstance.load(std::memory_order_acquire);
}

int InsuBoxDevice::manualMotorMove(float units, bool relative, uint8_t speed, uint8_t powerPct)
{
    if (!tryAcquireState(State::MANUAL_MOTOR))
    {
        LOG_ERR("Cannot start manual motor %s while state is %s", relative ? "deliver" : "move", getStateName());
        return -EBUSY;
    }

    const int err = relative ? mMotor.deliver(units, speed, powerPct) : mMotor.moveToPosition(units, speed, powerPct);
    if (err != 0)
    {
        mState.store(State::IDLE, std::memory_order_release);
    }
    return err;
}

int InsuBoxDevice::manualMotorSetPosition(float position)
{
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
    if (current == State::DELIVERING_BOLUS || current == State::PRIMING)
    {
        onStopBolusRequest();
        return;
    }
    mMotor.stop();
}
#endif // CONFIG_IB_PUMP_INSUBOX_MOTOR_SHELL
