#include <algorithm>
#include <pump/VirtualPumpDevice.h>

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

    k_work_reschedule(&mSubContainer.statusWork, K_SECONDS(5));
}

VirtualPumpDevice::~VirtualPumpDevice()
{
    LOG_DBG("VirtualPumpDevice destructor");
    struct k_work_sync sync = {};
    (void)k_work_cancel_delayable_sync(&mSubContainer.statusWork, &sync);
}

void VirtualPumpDevice::init()
{
    LOG_DBG("VirtualPumpDevice init");
    k_work_reschedule(&mSubContainer.statusWork, K_NO_WAIT);
}

void VirtualPumpDevice::onBolusRequest(float amount, time_t timestamp)
{
    LOG_DBG("Bolus request: %.2f at %lld", static_cast<double>(amount), static_cast<long long>(timestamp));
    mRetractCompleted = false;
    mSubContainer.requestedBolus = amount;
    mSubContainer.deliveredBolus = 0.0f;
    mSubContainer.requestedTimestamp = timestamp;

    k_work_reschedule(&mSubContainer.statusWork, K_NO_WAIT);
}

void VirtualPumpDevice::onStopBolusRequest()
{
    LOG_DBG("Stop bolus request");
    BolusProgressUpdate progress = {
        .requestedAmount = mSubContainer.requestedBolus,
        .requestedTimestamp = mSubContainer.requestedTimestamp,
        .deliveredAmount = mSubContainer.deliveredBolus,
        .deliveredTimestamp = 0,
        .completed = true,
    };
    mPumpDeviceCallback.bolusProgressUpdate(progress);

    mSubContainer.requestedBolus = 0.0f;
    k_work_reschedule(&mSubContainer.statusWork, K_NO_WAIT);
}

void VirtualPumpDevice::onRetractRequest()
{
    LOG_DBG("Retract request");
    mReservoirLevel = 300.0f;
    mPrimed = false;
    mRetractCompleted = true;
    mSubContainer.requestedBolus = 0.0f;
    mSubContainer.deliveredBolus = 0.0f;
    k_work_reschedule(&mSubContainer.statusWork, K_NO_WAIT);
}

void VirtualPumpDevice::onPrimeRequest()
{
    LOG_DBG("Prime request");
    constexpr float kPrimeReservoirConsumption = 10.0f;
    mReservoirLevel =
        (mReservoirLevel > kPrimeReservoirConsumption) ? (mReservoirLevel - kPrimeReservoirConsumption) : 0.0f;
    mPrimed = true;
    mRetractCompleted = false;
    mSubContainer.requestedBolus = 0.0f;
    mSubContainer.deliveredBolus = 0.0f;
    k_work_reschedule(&mSubContainer.statusWork, K_NO_WAIT);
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
}

void VirtualPumpDevice::stopAudioTone()
{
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

    PumpStatus status = {
        .therapyControlState = mPrimed ? TherapyControlState::RUN : TherapyControlState::STOP,
        .operationalState = mPrimed ? OperationalState::READY : OperationalState::STANDBY,
        .reservoirLevel = SFloat(mReservoirLevel),
        .reservoirAttached = true,
        .primed = mPrimed,
        .retractCompleted = mRetractCompleted ? std::optional<bool>(true) : std::nullopt,
    };

    mPumpDeviceCallback.pumpStatusUpdate(status);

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
        clock_gettime(CLOCK_REALTIME, &currentTime);
        BolusProgressUpdate progress = {
            .requestedAmount = origRequested,
            .requestedTimestamp = mSubContainer.requestedTimestamp,
            .deliveredAmount = mSubContainer.deliveredBolus,
            .deliveredTimestamp = currentTime.tv_sec,
            .completed = done,
        };
        mPumpDeviceCallback.bolusProgressUpdate(progress);
    }

    k_work_reschedule(&mSubContainer.statusWork, K_SECONDS(intervalSec));
}
