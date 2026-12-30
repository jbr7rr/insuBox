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

VirtualPumpDevice::VirtualPumpDevice(IPumpDeviceCallback &pumpDeviceCallback) : mPumpDeviceCallback(pumpDeviceCallback)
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
    bool shouldReport = false;
    bool abortedCal = false;
    uint8_t abortedCalPct = 0U;
    {
        utils::lock_guard lock(mMutex);
        if (mCalibrating)
        {
            mCalibrating = false;
            mCalibrated = false;
            mRetractCompleted = false;
            abortedCalPct = mCalPercent;
            abortedCal = true;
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
            shouldReport = true;
        }
    }

    if (abortedCal)
    {
        mPumpDeviceCallback.calibrationProgressUpdate(
            CalibrationProgressUpdate{abortedCalPct, true, CalibrationOutcome::ABORTED});
        k_work_reschedule(&mSubContainer.statusWork, K_NO_WAIT);
        return;
    }

    if (shouldReport)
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

void VirtualPumpDevice::onRetractRequest()
{
    LOG_DBG("Retract request");
    {
        utils::lock_guard lock(mMutex);
        mReservoirLevel = 300.0f;
        mPrimed = false;
        mRetractCompleted = true;
        mSubContainer.requestedBolus = 0.0f;
        mSubContainer.deliveredBolus = 0.0f;
    }
    k_work_reschedule(&mSubContainer.statusWork, K_NO_WAIT);
}

void VirtualPumpDevice::onPrimeRequest()
{
    LOG_DBG("Prime request");
    constexpr float kPrimeReservoirConsumption = 10.0f;
    {
        utils::lock_guard lock(mMutex);
        mReservoirLevel =
            (mReservoirLevel > kPrimeReservoirConsumption) ? (mReservoirLevel - kPrimeReservoirConsumption) : 0.0f;
        mPrimed = true;
        mRetractCompleted = false;
        mSubContainer.requestedBolus = 0.0f;
        mSubContainer.deliveredBolus = 0.0f;
    }
    k_work_reschedule(&mSubContainer.statusWork, K_NO_WAIT);
}

void VirtualPumpDevice::onCalibrateRequest()
{
    LOG_INF("Virtual calibrate request");
    {
        utils::lock_guard lock(mMutex);
        mCalibrated = false;
        mCalibrating = true;
        mCalPercent = 0U;
        mPrimed = false;
        mRetractCompleted = false;
        mSubContainer.requestedBolus = 0.0f;
        mSubContainer.deliveredBolus = 0.0f;
    }
    mPumpDeviceCallback.calibrationProgressUpdate(CalibrationProgressUpdate{0U, false, CalibrationOutcome::NONE});
    k_work_reschedule(&mSubContainer.statusWork, K_MSEC(250));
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

void VirtualPumpDevice::_updateStatus()
{
    LOG_DBG("VirtualPumpDevice update status");

    uint8_t intervalSec = 15;
    bool fastCalTick = false;
    PumpStatus status{};
    bool hasProgress = false;
    BolusProgressUpdate progress{};
    bool hasCalProgress = false;
    CalibrationProgressUpdate calProgress{};

    {
        utils::lock_guard lock(mMutex);
        if (mCalibrating)
        {
            mCalPercent = static_cast<uint8_t>(std::min<uint16_t>(100U, static_cast<uint16_t>(mCalPercent) + 25U));
            if (mCalPercent >= 100U)
            {
                mCalibrating = false;
                mCalibrated = true;
                mRetractCompleted = true;
                calProgress = CalibrationProgressUpdate{100U, true, CalibrationOutcome::PASSED};
            }
            else
            {
                fastCalTick = true;
                calProgress = CalibrationProgressUpdate{mCalPercent, false, CalibrationOutcome::NONE};
            }
            hasCalProgress = true;
        }

        status = {
            .therapyControlState = mPrimed ? TherapyControlState::RUN : TherapyControlState::STOP,
            .operationalState = mPrimed ? OperationalState::READY : OperationalState::STANDBY,
            .reservoirLevel = SFloat(mReservoirLevel),
            .reservoirAttached = true,
            .primed = mPrimed,
            .retractCompleted = mRetractCompleted ? std::optional<bool>(true) : std::nullopt,
            .calibrated = mCalibrated,
        };

        if (mSubContainer.deliveredBolus < mSubContainer.requestedBolus)
        {
            intervalSec = 2;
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

    k_work_reschedule(&mSubContainer.statusWork, fastCalTick ? K_MSEC(250) : K_SECONDS(intervalSec));
}
