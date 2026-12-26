#include <power/PowerService.h>

#include <power/IPowerDevice.h>
#include <pump/PumpServiceMessages.h>
#include <utils/MutexGuard.h>

#ifdef CONFIG_IB_POWER_INSUBOX
#include "insubox/InsuBoxPowerDevice.h"
#elif defined(CONFIG_IB_POWER_VIRTUAL)
#include <power/VirtualPowerDevice.h>
#endif

#include <cstdlib>
#include <errno.h>

#define LOG_LEVEL LOG_LEVEL_INF
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_power_service);

namespace
{
    struct SocPoint
    {
        uint16_t voltageMv;
        uint8_t socPct;
    };

    // 1S Li-Ion 18650 open-circuit voltage lookup table (descending voltage).
    constexpr SocPoint SOC_TABLE[] = {
        {4200U, 100U}, {4050U, 85U}, {3900U, 68U}, {3750U, 45U}, {3600U, 22U}, {3450U, 10U}, {3300U, 4U}, {3000U, 0U},
    };
    constexpr uint16_t VOLTAGE_PUBLISH_DELTA_MV = 25U;
    constexpr uint32_t USB_IRQ_DEBOUNCE_MS = 50U;
} // namespace

PowerService::PowerService(EventDispatcher &dispatcher, const PowerThresholds &thresholds, struct k_work_q &workQueue)
    : PowerService(dispatcher, getDefaultDevice(), thresholds, workQueue)
{
}

PowerService::PowerService(EventDispatcher &dispatcher, IPowerDevice &device, const PowerThresholds &thresholds,
                           struct k_work_q &workQueue)
    : mDispatcher(dispatcher), mDevice(device), mThresholds(thresholds), mWorkQueue(workQueue)
{
    k_mutex_init(&mMutex);
    if (mThresholds.debounceSamples == 0U)
    {
        mThresholds.debounceSamples = 1U;
    }
    mPollWork.service = this;
    k_work_init_delayable(&mPollWork.work, pollWorkHandler);
}

PowerService::~PowerService()
{
    struct k_work_sync sync = {};
    (void)k_work_cancel_delayable_sync(&mPollWork.work, &sync);
    if (mInitialized)
    {
        mDevice.deinit();
        mInitialized = false;
    }
}

IPowerDevice &PowerService::getDefaultDevice()
{
#ifdef CONFIG_IB_POWER_INSUBOX
    static InsuBoxPowerDevice instance;
    return instance;
#elif defined(CONFIG_IB_POWER_VIRTUAL)
    static VirtualPowerDevice instance;
    return instance;
#else
#error "No PowerService device backend selected (enable CONFIG_IB_POWER_INSUBOX or CONFIG_IB_POWER_VIRTUAL)"
#endif
}

int PowerService::init()
{
    const int initErr = mDevice.init(deviceStateChangeHandler, this);
    if (initErr != 0)
    {
        LOG_ERR("Failed to initialize power device: %d", initErr);
        return initErr;
    }

    mInitialized = true;
    const int pollErr = pollOnce();
    if (pollErr != 0)
    {
        LOG_WRN("Initial power sample failed: %d", pollErr);
    }

    if (mThresholds.pollIntervalMs > 0U)
    {
        schedulePoll(K_MSEC(mThresholds.pollIntervalMs));
    }
    return 0;
}

uint8_t PowerService::estimateSocPercent(uint16_t voltageMv)
{
    if (voltageMv >= SOC_TABLE[0].voltageMv)
    {
        return 100U;
    }
    constexpr size_t tableLen = sizeof(SOC_TABLE) / sizeof(SOC_TABLE[0]);
    if (voltageMv <= SOC_TABLE[tableLen - 1U].voltageMv)
    {
        return 0U;
    }

    for (size_t idx = 0U; idx + 1U < tableLen; ++idx)
    {
        const SocPoint &upper = SOC_TABLE[idx];
        const SocPoint &lower = SOC_TABLE[idx + 1U];
        if (voltageMv >= lower.voltageMv)
        {
            const uint32_t spanMv = static_cast<uint32_t>(upper.voltageMv - lower.voltageMv);
            const uint32_t offsetMv = static_cast<uint32_t>(voltageMv - lower.voltageMv);
            const uint32_t spanPct = static_cast<uint32_t>(upper.socPct - lower.socPct);
            return static_cast<uint8_t>(lower.socPct + ((offsetMv * spanPct) / spanMv));
        }
    }

    return 0U;
}

ChargeState PowerService::decodeChargeState(bool powerGood, bool charging)
{
    if (powerGood)
    {
        return charging ? ChargeState::CHARGING : ChargeState::CHARGED;
    }
    return charging ? ChargeState::FAULT : ChargeState::DISCHARGING;
}

BatteryLevel PowerService::evaluateNextLevelLocked(uint16_t voltageMv)
{
    const BatteryLevel current = mLastStatus.level;
    const uint8_t needed = mThresholds.debounceSamples;

    if (voltageMv <= mThresholds.criticalAssertMv)
    {
        mRecoveryConsecutiveCount = 0U;
        if (mCriticalConsecutiveCount < needed)
        {
            mCriticalConsecutiveCount++;
        }
        if (mLowConsecutiveCount < needed)
        {
            mLowConsecutiveCount++;
        }
        if (mCriticalConsecutiveCount >= needed)
        {
            return BatteryLevel::CRITICAL;
        }
        if (current == BatteryLevel::NORMAL && mLowConsecutiveCount >= needed)
        {
            return BatteryLevel::LOW;
        }
        return current;
    }

    mCriticalConsecutiveCount = 0U;

    if (current == BatteryLevel::CRITICAL)
    {
        if (voltageMv >= mThresholds.criticalClearMv)
        {
            if (mRecoveryConsecutiveCount < needed)
            {
                mRecoveryConsecutiveCount++;
            }
            if (mRecoveryConsecutiveCount >= needed)
            {
                mRecoveryConsecutiveCount = 0U;
                mLowConsecutiveCount = 0U;
                return (voltageMv >= mThresholds.lowClearMv) ? BatteryLevel::NORMAL : BatteryLevel::LOW;
            }
        }
        else
        {
            mRecoveryConsecutiveCount = 0U;
        }
        return BatteryLevel::CRITICAL;
    }

    if (voltageMv <= mThresholds.lowAssertMv)
    {
        mRecoveryConsecutiveCount = 0U;
        if (mLowConsecutiveCount < needed)
        {
            mLowConsecutiveCount++;
        }
        return (mLowConsecutiveCount >= needed) ? BatteryLevel::LOW : current;
    }

    mLowConsecutiveCount = 0U;

    if (current == BatteryLevel::LOW)
    {
        if (voltageMv >= mThresholds.lowClearMv)
        {
            if (mRecoveryConsecutiveCount < needed)
            {
                mRecoveryConsecutiveCount++;
            }
            if (mRecoveryConsecutiveCount >= needed)
            {
                mRecoveryConsecutiveCount = 0U;
                return BatteryLevel::NORMAL;
            }
        }
        else
        {
            mRecoveryConsecutiveCount = 0U;
        }
        return BatteryLevel::LOW;
    }

    mRecoveryConsecutiveCount = 0U;
    return BatteryLevel::NORMAL;
}

int PowerService::pollOnce()
{
    PowerSample sample{};
    const int readErr = mDevice.readSample(sample);
    if (readErr != 0)
    {
        LOG_ERR("Failed to sample power device: %d", readErr);
        return readErr;
    }

    BatteryStatus newStatus{};
    bool publishStatus = false;
    bool publishUsb = false;
    bool usbState = false;
    bool emitLowAnnunciation = false;
    bool cancelLowAnnunciation = false;
    bool emitCriticalAnnunciation = false;
    bool cancelCriticalAnnunciation = false;

    {
        MutexGuard lock(mMutex);

        const BatteryStatus prev = mLastStatus;
        newStatus.batteryValid = sample.batteryValid;
        newStatus.chargeState = decodeChargeState(sample.powerGood, sample.charging);
        newStatus.usbConnected = sample.usbConnected;

        if (sample.batteryValid)
        {
            newStatus.voltageMv = sample.batteryMv;
            newStatus.socPercent = estimateSocPercent(sample.batteryMv);
            newStatus.level = evaluateNextLevelLocked(sample.batteryMv);
        }
        else
        {
            newStatus.voltageMv = prev.voltageMv;
            newStatus.socPercent = prev.socPercent;
            newStatus.level = prev.level;
        }

        const int voltageDelta = std::abs(static_cast<int>(newStatus.voltageMv) - static_cast<int>(prev.voltageMv));
        publishStatus = !mHasPublishedStatus || (newStatus.level != prev.level) ||
                        (newStatus.chargeState != prev.chargeState) || (newStatus.usbConnected != prev.usbConnected) ||
                        (newStatus.socPercent != prev.socPercent) || (newStatus.batteryValid != prev.batteryValid) ||
                        (voltageDelta >= static_cast<int>(VOLTAGE_PUBLISH_DELTA_MV));

        if (!mHasPublishedUsb)
        {
            // Publish initial USB state if connected on boot so PumpService interlock engages immediately.
            publishUsb = newStatus.usbConnected;
            mHasPublishedUsb = true;
        }
        else if (newStatus.usbConnected != prev.usbConnected)
        {
            publishUsb = true;
        }
        usbState = newStatus.usbConnected;

        if (newStatus.level != prev.level)
        {
            if (newStatus.level == BatteryLevel::LOW)
            {
                emitLowAnnunciation = (prev.level == BatteryLevel::NORMAL);
                cancelCriticalAnnunciation = (prev.level == BatteryLevel::CRITICAL);
            }
            else if (newStatus.level == BatteryLevel::CRITICAL)
            {
                emitCriticalAnnunciation = true;
            }
            else
            {
                cancelLowAnnunciation = (prev.level == BatteryLevel::LOW || prev.level == BatteryLevel::CRITICAL);
                cancelCriticalAnnunciation = (prev.level == BatteryLevel::CRITICAL);
            }
        }

        mLastStatus = newStatus;
        mHasPublishedStatus = true;
    }

    if (publishUsb)
    {
        LOG_INF("USB connection state changed: %s", usbState ? "connected" : "disconnected");
        mDispatcher.dispatch(UsbConnectionStateChanged{usbState});
    }
    if (emitLowAnnunciation)
    {
        mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::BATTERY_LOW, false});
    }
    if (emitCriticalAnnunciation)
    {
        mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::BATTERY_EMPTY, false});
    }
    if (cancelCriticalAnnunciation)
    {
        mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::BATTERY_EMPTY, true});
    }
    if (cancelLowAnnunciation)
    {
        mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::BATTERY_LOW, true});
    }
    if (publishStatus)
    {
        mDispatcher.dispatch(newStatus);
    }

    return 0;
}

BatteryStatus PowerService::getLastStatus() const
{
    MutexGuard lock(mMutex);
    return mLastStatus;
}

void PowerService::schedulePoll(k_timeout_t delay)
{
    (void)k_work_reschedule_for_queue(&mWorkQueue, &mPollWork.work, delay);
}

void PowerService::pollWorkHandler(struct k_work *work)
{
    if (work == nullptr)
    {
        return;
    }
    PollWork *pollWork = CONTAINER_OF(k_work_delayable_from_work(work), PollWork, work);
    if (pollWork->service == nullptr)
    {
        return;
    }
    (void)pollWork->service->pollOnce();
    if (pollWork->service->mThresholds.pollIntervalMs > 0U)
    {
        pollWork->service->schedulePoll(K_MSEC(pollWork->service->mThresholds.pollIntervalMs));
    }
}

void PowerService::deviceStateChangeHandler(void *ctx)
{
    if (ctx == nullptr)
    {
        return;
    }
    static_cast<PowerService *>(ctx)->schedulePoll(K_MSEC(USB_IRQ_DEBOUNCE_MS));
}
