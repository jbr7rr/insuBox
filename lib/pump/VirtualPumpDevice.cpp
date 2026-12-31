#include <algorithm>
#include <pump/VirtualPumpDevice.h>

#ifdef CONFIG_IB_PUMP_VIRTUAL_SDL_AUDIO
#include "virtual_buzzer_sdl_bottom.h"
#endif

#define LOG_LEVEL LOG_LEVEL_DBG
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_virtual_pump_device);

namespace
{
    constexpr float kReservoirCapacityUnits = 300.0f;
    constexpr float kPrimeReservoirConsumptionUnits = 10.0f;
    constexpr uint32_t kIdleStatusIntervalMs = 15000U;
    constexpr uint32_t kBolusTickIntervalMs = 2000U;

    const char *audioToneName(AudioTone tone)
    {
        switch (tone)
        {
        case AudioTone::CRITICAL_ALARM:
            return "CRITICAL_ALARM";
        case AudioTone::WARNING_ALARM:
            return "WARNING_ALARM";
        case AudioTone::HMI_WELCOME:
            return "HMI_WELCOME";
        case AudioTone::HMI_KEY_CLICK:
            return "HMI_KEY_CLICK";
        case AudioTone::HMI_CONFIRM:
            return "HMI_CONFIRM";
        case AudioTone::HMI_SUCCESS:
            return "HMI_SUCCESS";
        case AudioTone::NONE:
        default:
            return "NONE";
        }
    }
} // namespace

VirtualPumpDevice::VirtualPumpDevice(IPumpDeviceCallback &pumpDeviceCallback)
    : VirtualPumpDevice(pumpDeviceCallback, TimingConfig{})
{
}

VirtualPumpDevice::VirtualPumpDevice(IPumpDeviceCallback &pumpDeviceCallback, TimingConfig timing)
    : mPumpDeviceCallback(pumpDeviceCallback), mTiming(timing)
{
    LOG_DBG("VirtualPumpDevice constructor");

    mSubContainer.pumpDevice = this;
    mSubContainer.requestedBolus = 0.0f;
    mSubContainer.deliveredBolus = 0.0f;
    k_work_init_delayable(&mSubContainer.statusWork, [](struct k_work *work) {
        auto *container = CONTAINER_OF(work, SubContainer, statusWork);
        container->pumpDevice->_updateStatus();
    });
}

VirtualPumpDevice::~VirtualPumpDevice()
{
    LOG_DBG("VirtualPumpDevice destructor");
#ifdef CONFIG_IB_PUMP_VIRTUAL_SDL_AUDIO
    virtual_buzzer_sdl_stop();
#endif
    struct k_work_sync sync = {};
    (void)k_work_cancel_delayable_sync(&mSubContainer.statusWork, &sync);
}

void VirtualPumpDevice::init()
{
    LOG_DBG("VirtualPumpDevice init");
    k_work_reschedule(&mSubContainer.statusWork, K_NO_WAIT);
}

void VirtualPumpDevice::onBolusRequest(float amount, time_t timestamp, uint32_t deliveryId)
{
    LOG_DBG("Bolus request: %.2f at %lld", static_cast<double>(amount), static_cast<long long>(timestamp));
    {
        utils::lock_guard lock(mMutex);
        mRetractCompleted = false;
        mSubContainer.requestedBolus = amount;
        mSubContainer.deliveredBolus = 0.0f;
        mSubContainer.requestedTimestamp = timestamp;
        mSubContainer.deliveryId = deliveryId;
    }

    k_work_reschedule(&mSubContainer.statusWork, K_NO_WAIT);
}

void VirtualPumpDevice::onStopBolusRequest()
{
    LOG_DBG("Stop bolus request");
    BolusProgressUpdate progress{};
    bool shouldReportBolus = false;
    bool abortedCal = false;
    bool abortedOp = false;
    uint8_t abortedCalPct = 0U;
    {
        utils::lock_guard lock(mMutex);
        if (mActiveOp == ActiveOp::CALIBRATING)
        {
            mActiveOp = ActiveOp::NONE;
            mCalibrated = false;
            mRetractCompleted = false;
            abortedCalPct = mCalPercent;
            abortedCal = true;
        }
        else if (mActiveOp == ActiveOp::PRIMING || mActiveOp == ActiveOp::RETRACTING)
        {
            mActiveOp = ActiveOp::NONE;
            mPrimed = false;
            mRetractCompleted = false;
            abortedOp = true;
        }
        else if (mSubContainer.requestedBolus > 0.0f)
        {
            progress = {
                .requestedAmount = mSubContainer.requestedBolus,
                .requestedTimestamp = mSubContainer.requestedTimestamp,
                .deliveredAmount = mSubContainer.deliveredBolus,
                .deliveredTimestamp = 0,
                .completed = true,
            };
            mSubContainer.requestedBolus = 0.0f;
            shouldReportBolus = true;
        }
    }

    if (abortedCal)
    {
        mPumpDeviceCallback.calibrationProgressUpdate(
            CalibrationProgressUpdate{abortedCalPct, true, CalibrationOutcome::ABORTED});
        k_work_reschedule(&mSubContainer.statusWork, K_NO_WAIT);
        return;
    }

    if (abortedOp)
    {
        k_work_reschedule(&mSubContainer.statusWork, K_NO_WAIT);
        return;
    }

    if (shouldReportBolus)
    {
        mPumpDeviceCallback.bolusProgressUpdate(progress);
        k_work_reschedule(&mSubContainer.statusWork, K_NO_WAIT);
    }
}

void VirtualPumpDevice::onCancelDelivery(uint32_t deliveryId)
{
    bool matches = false;
    {
        utils::lock_guard lock(mMutex);
        matches = (mSubContainer.requestedBolus > 0.0f && mSubContainer.deliveryId == deliveryId);
    }
    if (matches)
    {
        onStopBolusRequest();
    }
}

uint32_t VirtualPumpDevice::computeRetractStepsLocked() const
{
    const uint32_t tickMs = std::max<uint32_t>(1U, mTiming.retractTickMs);
    const uint32_t minMs = std::max<uint32_t>(tickMs, mTiming.retractMinMs);
    const uint32_t maxMs = std::max<uint32_t>(minMs, mTiming.retractMaxMs);
    const float usedUnits = std::clamp(kReservoirCapacityUnits - mReservoirLevel, 0.0f, kReservoirCapacityUnits);
    const float fraction = usedUnits / kReservoirCapacityUnits;
    const uint32_t durationMs = minMs + static_cast<uint32_t>(fraction * static_cast<float>(maxMs - minMs));
    return std::max<uint32_t>(1U, (durationMs + tickMs - 1U) / tickMs);
}

void VirtualPumpDevice::onRetractRequest()
{
    LOG_DBG("Retract request");
    PumpStatus status{};
    uint32_t tickMs = 0U;
    {
        utils::lock_guard lock(mMutex);
        mPrimed = false;
        mRetractCompleted = false;
        mActiveOp = ActiveOp::RETRACTING;
        mOpStep = 0U;
        mOpTotalSteps = computeRetractStepsLocked();
        mOpStartReservoir = mReservoirLevel;
        mSubContainer.requestedBolus = 0.0f;
        mSubContainer.deliveredBolus = 0.0f;
        tickMs = std::max<uint32_t>(1U, mTiming.retractTickMs);
        status = {
            .therapyControlState = TherapyControlState::STOP,
            .operationalState = OperationalState::PREPARING,
            .reservoirLevel = SFloat(mReservoirLevel),
            .reservoirAttached = true,
            .primed = false,
            .retractCompleted = false,
            .calibrated = mCalibrated,
        };
    }
    mPumpDeviceCallback.pumpStatusUpdate(status);
    k_work_reschedule(&mSubContainer.statusWork, K_MSEC(tickMs));
}

void VirtualPumpDevice::onPrimeRequest()
{
    LOG_DBG("Prime request");
    PumpStatus status{};
    uint32_t tickMs = 0U;
    {
        utils::lock_guard lock(mMutex);
        mPrimed = false;
        mRetractCompleted = false;
        mActiveOp = ActiveOp::PRIMING;
        mOpStep = 0U;
        mOpTotalSteps = std::max<uint32_t>(1U, mTiming.primeSteps);
        mOpStartReservoir = mReservoirLevel;
        mSubContainer.requestedBolus = 0.0f;
        mSubContainer.deliveredBolus = 0.0f;
        tickMs = std::max<uint32_t>(1U, mTiming.primeStepMs);
        status = {
            .therapyControlState = TherapyControlState::STOP,
            .operationalState = OperationalState::PRIMING,
            .reservoirLevel = SFloat(mReservoirLevel),
            .reservoirAttached = true,
            .primed = false,
            .retractCompleted = std::nullopt,
            .calibrated = mCalibrated,
        };
    }
    mPumpDeviceCallback.pumpStatusUpdate(status);
    k_work_reschedule(&mSubContainer.statusWork, K_MSEC(tickMs));
}

void VirtualPumpDevice::onCalibrateRequest()
{
    LOG_INF("Virtual calibrate request");
    uint32_t tickMs = 0U;
    {
        utils::lock_guard lock(mMutex);
        mCalibrated = false;
        mActiveOp = ActiveOp::CALIBRATING;
        mCalPercent = 0U;
        mPrimed = false;
        mRetractCompleted = false;
        mSubContainer.requestedBolus = 0.0f;
        mSubContainer.deliveredBolus = 0.0f;
        tickMs = std::max<uint32_t>(1U, mTiming.calibrateTickMs);
    }
    mPumpDeviceCallback.calibrationProgressUpdate(CalibrationProgressUpdate{0U, false, CalibrationOutcome::NONE});
    k_work_reschedule(&mSubContainer.statusWork, K_MSEC(tickMs));
}

void VirtualPumpDevice::playAudioTone(AudioTone tone)
{
    if (tone == AudioTone::NONE)
    {
        stopAudioTone();
        return;
    }

    mActiveAudioTone = tone;
    ++mAudioPlayCount;
    if (tone == AudioTone::CRITICAL_ALARM)
    {
        LOG_WRN("[VIRTUAL BUZZER] PLAY %s (count=%u)", audioToneName(tone), mAudioPlayCount);
    }
    else if (tone == AudioTone::WARNING_ALARM)
    {
        LOG_INF("[VIRTUAL BUZZER] PLAY %s (count=%u)", audioToneName(tone), mAudioPlayCount);
    }
    else
    {
        LOG_DBG("[VIRTUAL BUZZER] PLAY %s (count=%u)", audioToneName(tone), mAudioPlayCount);
    }

#ifdef CONFIG_IB_PUMP_VIRTUAL_SDL_AUDIO
    switch (tone)
    {
    case AudioTone::CRITICAL_ALARM: {
        static constexpr int kFreqs[] = {3520, 2349};
        static constexpr int kDurs[] = {300, 300};
        virtual_buzzer_sdl_play_notes(kFreqs, kDurs, 2U, 1.0f);
        break;
    }
    case AudioTone::WARNING_ALARM: {
        static constexpr int kFreqs[] = {392, 0, 392, 0, 392};
        static constexpr int kDurs[] = {120, 40, 120, 40, 260};
        virtual_buzzer_sdl_play_notes(kFreqs, kDurs, 5U, 0.8f);
        break;
    }
    case AudioTone::HMI_WELCOME: {
        static constexpr int kFreqs[] = {523, 659, 784};
        static constexpr int kDurs[] = {150, 150, 200};
        virtual_buzzer_sdl_play_notes(kFreqs, kDurs, 3U, 0.8f);
        break;
    }
    case AudioTone::HMI_KEY_CLICK: {
        static constexpr int kFreqs[] = {220};
        static constexpr int kDurs[] = {25};
        virtual_buzzer_sdl_play_notes(kFreqs, kDurs, 1U, 0.5f);
        break;
    }
    case AudioTone::HMI_CONFIRM: {
        static constexpr int kFreqs[] = {659, 740};
        static constexpr int kDurs[] = {100, 100};
        virtual_buzzer_sdl_play_notes(kFreqs, kDurs, 2U, 0.6f);
        break;
    }
    case AudioTone::HMI_SUCCESS: {
        static constexpr int kFreqs[] = {1047, 1319, 1568};
        static constexpr int kDurs[] = {100, 100, 200};
        virtual_buzzer_sdl_play_notes(kFreqs, kDurs, 3U, 0.6f);
        break;
    }
    case AudioTone::NONE:
    default:
        virtual_buzzer_sdl_stop();
        break;
    }
#endif
}

void VirtualPumpDevice::stopAudioTone()
{
#ifdef CONFIG_IB_PUMP_VIRTUAL_SDL_AUDIO
    virtual_buzzer_sdl_stop();
#endif
    if (mActiveAudioTone != AudioTone::NONE)
    {
        LOG_INF("[VIRTUAL BUZZER] STOP (was %s)", audioToneName(mActiveAudioTone));
        mActiveAudioTone = AudioTone::NONE;
    }
}

void VirtualPumpDevice::advancePrimeLocked(uint32_t &nextDelayMs)
{
    ++mOpStep;
    const float fraction = std::min(1.0f, static_cast<float>(mOpStep) / static_cast<float>(mOpTotalSteps));
    const float targetLevel = std::max(0.0f, mOpStartReservoir - kPrimeReservoirConsumptionUnits * fraction);
    mReservoirLevel = targetLevel;

    if (mOpStep >= mOpTotalSteps || mReservoirLevel <= 1e-4f)
    {
        mActiveOp = ActiveOp::NONE;
        mPrimed = (mReservoirLevel > 1e-4f);
        mRetractCompleted = false;
        nextDelayMs = kIdleStatusIntervalMs;
    }
    else
    {
        nextDelayMs = std::max<uint32_t>(1U, mTiming.primeStepMs);
    }
}

void VirtualPumpDevice::advanceRetractLocked(uint32_t &nextDelayMs)
{
    ++mOpStep;
    const float fraction = std::min(1.0f, static_cast<float>(mOpStep) / static_cast<float>(mOpTotalSteps));
    mReservoirLevel = mOpStartReservoir + (kReservoirCapacityUnits - mOpStartReservoir) * fraction;

    if (mOpStep >= mOpTotalSteps)
    {
        mReservoirLevel = kReservoirCapacityUnits;
        mActiveOp = ActiveOp::NONE;
        mPrimed = false;
        mRetractCompleted = true;
        nextDelayMs = kIdleStatusIntervalMs;
    }
    else
    {
        nextDelayMs = std::max<uint32_t>(1U, mTiming.retractTickMs);
    }
}

void VirtualPumpDevice::advanceCalibrateLocked(uint32_t &nextDelayMs, bool &hasCalProgress,
                                               CalibrationProgressUpdate &calProgress)
{
    const uint8_t stepPct = std::max<uint8_t>(1U, mTiming.calibrateStepPct);
    mCalPercent = static_cast<uint8_t>(std::min<uint16_t>(100U, static_cast<uint16_t>(mCalPercent) + stepPct));
    if (mCalPercent >= 100U)
    {
        mActiveOp = ActiveOp::NONE;
        mCalibrated = true;
        mRetractCompleted = true;
        mReservoirLevel = kReservoirCapacityUnits;
        calProgress = CalibrationProgressUpdate{100U, true, CalibrationOutcome::PASSED};
        nextDelayMs = kIdleStatusIntervalMs;
    }
    else
    {
        calProgress = CalibrationProgressUpdate{mCalPercent, false, CalibrationOutcome::NONE};
        nextDelayMs = std::max<uint32_t>(1U, mTiming.calibrateTickMs);
    }
    hasCalProgress = true;
}

void VirtualPumpDevice::advanceBolusLocked(uint32_t &nextDelayMs, bool &hasProgress, BolusProgressUpdate &progress)
{
    if (mSubContainer.deliveredBolus >= mSubContainer.requestedBolus)
    {
        return;
    }

    nextDelayMs = kBolusTickIntervalMs;
    const float origRequested = mSubContainer.requestedBolus;
    const float remainingReq = origRequested - mSubContainer.deliveredBolus;
    const float step = std::min({0.1f, remainingReq, std::max(0.0f, mReservoirLevel)});
    mSubContainer.deliveredBolus += step;
    mReservoirLevel = std::max(0.0f, mReservoirLevel - step);
    const bool emptyStop = (mReservoirLevel <= 1e-4f);
    const bool done = emptyStop || (mSubContainer.deliveredBolus >= origRequested);
    if (done)
    {
        mSubContainer.requestedBolus = 0.0f;
    }
    struct timespec currentTime;
    (void)sys_clock_gettime(SYS_CLOCK_REALTIME, &currentTime);
    progress = {
        .requestedAmount = origRequested,
        .requestedTimestamp = mSubContainer.requestedTimestamp,
        .deliveredAmount = mSubContainer.deliveredBolus,
        .deliveredTimestamp = currentTime.tv_sec,
        .completed = done,
    };
    hasProgress = true;
}

void VirtualPumpDevice::_updateStatus()
{
    LOG_DBG("VirtualPumpDevice update status");

    uint32_t nextDelayMs = kIdleStatusIntervalMs;
    PumpStatus status{};
    bool hasProgress = false;
    BolusProgressUpdate progress{};
    bool hasCalProgress = false;
    CalibrationProgressUpdate calProgress{};

    {
        utils::lock_guard lock(mMutex);
        if (mActiveOp == ActiveOp::PRIMING)
        {
            advancePrimeLocked(nextDelayMs);
        }
        else if (mActiveOp == ActiveOp::RETRACTING)
        {
            advanceRetractLocked(nextDelayMs);
        }
        else if (mActiveOp == ActiveOp::CALIBRATING)
        {
            advanceCalibrateLocked(nextDelayMs, hasCalProgress, calProgress);
        }

        OperationalState opState = mPrimed ? OperationalState::READY : OperationalState::STANDBY;
        if (mActiveOp == ActiveOp::PRIMING)
        {
            opState = OperationalState::PRIMING;
        }
        else if (mActiveOp == ActiveOp::RETRACTING)
        {
            opState = OperationalState::PREPARING;
        }

        status = {
            .therapyControlState = mPrimed ? TherapyControlState::RUN : TherapyControlState::STOP,
            .operationalState = opState,
            .reservoirLevel = SFloat(mReservoirLevel),
            .reservoirAttached = true,
            .primed = mPrimed,
            .retractCompleted = mRetractCompleted,
            .calibrated = mCalibrated,
        };

        if (mActiveOp == ActiveOp::NONE)
        {
            advanceBolusLocked(nextDelayMs, hasProgress, progress);
        }
    }

    mPumpDeviceCallback.pumpStatusUpdate(status);
    if (hasCalProgress)
    {
        mPumpDeviceCallback.calibrationProgressUpdate(calProgress);
    }
    if (hasProgress)
    {
        mPumpDeviceCallback.bolusProgressUpdate(progress);
    }

    k_work_reschedule(&mSubContainer.statusWork, K_MSEC(nextDelayMs));
}
