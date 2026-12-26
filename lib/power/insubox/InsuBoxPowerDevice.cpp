#include "InsuBoxPowerDevice.h"

#include <errno.h>
#include <zephyr/devicetree.h>
#ifdef CONFIG_ADC
#include <zephyr/drivers/adc.h>
#endif

#define LOG_LEVEL LOG_LEVEL_INF
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_insubox_power_device);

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

#if DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(chrg_pg))
    const struct gpio_dt_spec sChrgPgPin = GPIO_DT_SPEC_GET(DT_ALIAS(chrg_pg), gpios);
#endif

#if DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(chrg_stat))
    const struct gpio_dt_spec sChrgStatPin = GPIO_DT_SPEC_GET(DT_ALIAS(chrg_stat), gpios);
#elif DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(chrg_stat1))
    const struct gpio_dt_spec sChrgStatPin = GPIO_DT_SPEC_GET(DT_ALIAS(chrg_stat1), gpios);
#endif

#if defined(CONFIG_ADC) && DT_NODE_HAS_PROP(DT_PATH(zephyr_user), io_channels)
    const struct adc_dt_spec sBatAdc = ADC_DT_SPEC_GET_BY_IDX(DT_PATH(zephyr_user), 0);
    constexpr bool HAS_BAT_ADC = true;
    constexpr uint8_t ADC_SAMPLE_COUNT = 4U;
#else
    constexpr bool HAS_BAT_ADC = false;
#endif
} // namespace

InsuBoxPowerDevice::InsuBoxPowerDevice(uint32_t pollIntervalMs, const InsuBoxBatteryThresholds &thresholds,
                                       struct k_work_q &workQueue)
    : mPollIntervalMs(pollIntervalMs), mThresholds(thresholds), mWorkQueue(workQueue)
{
    if (mThresholds.debounceSamples == 0U)
    {
        mThresholds.debounceSamples = 1U;
    }
    mPollWork.device = this;
    k_work_init_delayable(&mPollWork.work, pollWorkHandler);
}

InsuBoxPowerDevice::~InsuBoxPowerDevice()
{
    deinit();
}

uint8_t InsuBoxPowerDevice::estimateSocPercent(uint16_t voltageMv)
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

ChargeState InsuBoxPowerDevice::decodeChargeState(bool powerGood, bool charging)
{
    if (powerGood)
    {
        return charging ? ChargeState::CHARGING : ChargeState::CHARGED;
    }
    return charging ? ChargeState::FAULT : ChargeState::DISCHARGING;
}

BatteryLevel InsuBoxPowerDevice::evaluateNextLevel(uint16_t voltageMv)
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
            mLastStatus.level = BatteryLevel::CRITICAL;
        }
        else if (current == BatteryLevel::NORMAL && mLowConsecutiveCount >= needed)
        {
            mLastStatus.level = BatteryLevel::LOW;
        }
        return mLastStatus.level;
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
                // Always step from CRITICAL to LOW first; returning to NORMAL requires
                // `needed` consecutive samples >= lowClearMv.
                mLastStatus.level = BatteryLevel::LOW;
            }
        }
        else
        {
            mRecoveryConsecutiveCount = 0U;
        }
        return mLastStatus.level;
    }

    if (voltageMv <= mThresholds.lowAssertMv)
    {
        mRecoveryConsecutiveCount = 0U;
        if (mLowConsecutiveCount < needed)
        {
            mLowConsecutiveCount++;
        }
        if (mLowConsecutiveCount >= needed)
        {
            mLastStatus.level = BatteryLevel::LOW;
        }
        return mLastStatus.level;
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
                mLastStatus.level = BatteryLevel::NORMAL;
            }
        }
        else
        {
            mRecoveryConsecutiveCount = 0U;
        }
        return mLastStatus.level;
    }

    mRecoveryConsecutiveCount = 0U;
    mLastStatus.level = BatteryLevel::NORMAL;
    return mLastStatus.level;
}

int InsuBoxPowerDevice::init(IPowerCallback &callback)
{
    mCallback = &callback;

#if DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(chrg_pg))
    if (gpio_is_ready_dt(&sChrgPgPin))
    {
        const int cfgErr = gpio_pin_configure_dt(&sChrgPgPin, GPIO_INPUT);
        if (cfgErr == 0)
        {
            mPgInputReady = true;
            mPgCb.device = this;
            gpio_init_callback(&mPgCb.cb, pgIrqHandler, BIT(sChrgPgPin.pin));
            int irqErr = gpio_add_callback_dt(&sChrgPgPin, &mPgCb.cb);
            if (irqErr == 0)
            {
                irqErr = gpio_pin_interrupt_configure_dt(&sChrgPgPin, GPIO_INT_EDGE_BOTH);
            }
            if (irqErr == 0)
            {
                mPgIrqReady = true;
            }
            else
            {
                LOG_WRN("Failed to configure CHRG_PG IRQ (falling back to polling): %d", irqErr);
            }
        }
        else
        {
            LOG_WRN("Failed to configure CHRG_PG GPIO input: %d", cfgErr);
        }
    }
#endif

#if DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(chrg_stat)) || DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(chrg_stat1))
    if (gpio_is_ready_dt(&sChrgStatPin))
    {
        const int err = gpio_pin_configure_dt(&sChrgStatPin, GPIO_INPUT);
        if (err == 0)
        {
            mStatReady = true;
        }
        else
        {
            LOG_WRN("Failed to configure CHRG_STAT GPIO: %d", err);
        }
    }
#endif

#if defined(CONFIG_ADC) && DT_NODE_HAS_PROP(DT_PATH(zephyr_user), io_channels)
    if (adc_is_ready_dt(&sBatAdc))
    {
        const int err = adc_channel_setup_dt(&sBatAdc);
        if (err == 0)
        {
            mAdcReady = true;
        }
        else
        {
            LOG_WRN("Failed to set up BAT_MEAS ADC channel: %d", err);
        }
    }
#endif

    mInitialized = true;
    LOG_INF("InsuBoxPowerDevice initialized (pgIn=%d, pgIrq=%d, stat=%d, adc=%d)", mPgInputReady ? 1 : 0,
            mPgIrqReady ? 1 : 0, mStatReady ? 1 : 0, mAdcReady ? 1 : 0);

    const int sampleErr = sampleAndNotify();
    if (sampleErr != 0)
    {
        LOG_WRN("Initial hardware power sample failed: %d", sampleErr);
    }

    const uint32_t pollMs = effectivePollIntervalMs();
    if (pollMs > 0U)
    {
        schedulePeriodicPoll(K_MSEC(pollMs));
    }
    return 0;
}

void InsuBoxPowerDevice::deinit()
{
    if (!mInitialized)
    {
        return;
    }

#if DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(chrg_pg))
    if (mPgIrqReady)
    {
        (void)gpio_pin_interrupt_configure_dt(&sChrgPgPin, GPIO_INT_DISABLE);
        (void)gpio_remove_callback_dt(&sChrgPgPin, &mPgCb.cb);
    }
#endif

    struct k_work_sync sync = {};
    (void)k_work_cancel_delayable_sync(&mPollWork.work, &sync);

    mCallback = nullptr;
    mPgInputReady = false;
    mPgIrqReady = false;
    mStatReady = false;
    mAdcReady = false;
    mInitialized = false;
}

int InsuBoxPowerDevice::readBatteryVoltageMv(uint16_t &voltageMv)
{
#if defined(CONFIG_ADC) && DT_NODE_HAS_PROP(DT_PATH(zephyr_user), io_channels)
    if (!mAdcReady)
    {
        return -ENODEV;
    }

    int32_t sumMv = 0;
    for (uint8_t idx = 0U; idx < ADC_SAMPLE_COUNT; ++idx)
    {
        int16_t rawSample = 0;
        struct adc_sequence sequence = {};
        sequence.buffer = &rawSample;
        sequence.buffer_size = sizeof(rawSample);
        (void)adc_sequence_init_dt(&sBatAdc, &sequence);

        const int readErr = adc_read_dt(&sBatAdc, &sequence);
        if (readErr != 0)
        {
            return readErr;
        }

        int32_t sampleMv = static_cast<int32_t>(rawSample);
        const int convErr = adc_raw_to_millivolts_dt(&sBatAdc, &sampleMv);
        if (convErr != 0)
        {
            return convErr;
        }
        sumMv += sampleMv;
    }

    const int32_t avgPinMv = sumMv / static_cast<int32_t>(ADC_SAMPLE_COUNT);
    if (avgPinMv < 0)
    {
        voltageMv = 0U;
        return 0;
    }

    const int64_t scaledMv =
        (static_cast<int64_t>(avgPinMv) * CONFIG_IB_POWER_BAT_DIVIDER_NUM) / CONFIG_IB_POWER_BAT_DIVIDER_DEN;
    voltageMv = (scaledMv > 65535LL) ? 65535U : static_cast<uint16_t>(scaledMv);
    return 0;
#else
    (void)voltageMv;
    return -ENOTSUP;
#endif
}

int InsuBoxPowerDevice::sampleAndNotify()
{
    if (!mInitialized || mCallback == nullptr)
    {
        return -ENODEV;
    }

    bool powerGood = false;
    bool pgValid = false;
    bool charging = false;
    bool statValid = false;

#if DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(chrg_pg))
    if (mPgInputReady)
    {
        const int pgVal = gpio_pin_get_dt(&sChrgPgPin);
        if (pgVal >= 0)
        {
            powerGood = (pgVal > 0);
            pgValid = true;
        }
        else
        {
            LOG_ERR("CHRG_PG read failed (%d); failing USB interlock closed", pgVal);
        }
    }
    else
    {
        LOG_ERR("CHRG_PG input not ready; failing USB interlock closed");
    }
#else
    pgValid = true;
#endif

#if DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(chrg_stat)) || DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(chrg_stat1))
    if (mStatReady)
    {
        const int statVal = gpio_pin_get_dt(&sChrgStatPin);
        if (statVal >= 0)
        {
            charging = (statVal > 0);
            statValid = true;
        }
        else
        {
            LOG_WRN("CHRG_STAT read failed (%d); preserving CHRG_PG state", statVal);
        }
    }
#endif

    BatteryStatus status = mLastStatus;
    if (!pgValid)
    {
        // Fail closed: keep delivery inhibited until a valid disconnected CHRG_PG reading arrives.
        status.usbConnected = true;
        status.chargeState = ChargeState::FAULT;
    }
    else
    {
        status.usbConnected = powerGood;
        status.chargeState = statValid ? decodeChargeState(powerGood, charging)
                                       : (powerGood ? ChargeState::CHARGING : ChargeState::DISCHARGING);
    }
    status.batteryValid = false;

    if (HAS_BAT_ADC && mAdcReady)
    {
        uint16_t voltageMv = 0U;
        const int adcErr = readBatteryVoltageMv(voltageMv);
        if (adcErr == 0)
        {
            status.voltageMv = voltageMv;
            status.socPercent = estimateSocPercent(voltageMv);
            status.level = evaluateNextLevel(voltageMv);
            status.batteryValid = true;
        }
        else
        {
            LOG_WRN("BAT_MEAS ADC read failed: %d", adcErr);
        }
    }

    mLastStatus = status;
    mCallback->onBatteryStatus(status);
    return 0;
}

uint32_t InsuBoxPowerDevice::effectivePollIntervalMs() const
{
#if DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(chrg_pg))
    if (!mPgIrqReady)
    {
        // Without a working CHRG_PG edge IRQ, cap the poll interval so USB attachment is
        // still detected promptly rather than waiting for the 30 s battery poll cadence.
        if (mPollIntervalMs == 0U || mPollIntervalMs > PG_FALLBACK_POLL_INTERVAL_MS)
        {
            return PG_FALLBACK_POLL_INTERVAL_MS;
        }
    }
#endif
    return mPollIntervalMs;
}

void InsuBoxPowerDevice::schedulePeriodicPoll(k_timeout_t delay)
{
    // Use schedule (not reschedule) so a shorter pending IRQ debounce deadline is never overwritten.
    (void)k_work_schedule_for_queue(&mWorkQueue, &mPollWork.work, delay);
}

void InsuBoxPowerDevice::rescheduleIrqPoll(k_timeout_t delay)
{
    (void)k_work_reschedule_for_queue(&mWorkQueue, &mPollWork.work, delay);
}

void InsuBoxPowerDevice::pollWorkHandler(struct k_work *work)
{
    if (work == nullptr)
    {
        return;
    }
    PollWork *pollWork = CONTAINER_OF(k_work_delayable_from_work(work), PollWork, work);
    if (pollWork->device == nullptr)
    {
        return;
    }
    (void)pollWork->device->sampleAndNotify();
    const uint32_t pollMs = pollWork->device->effectivePollIntervalMs();
    if (pollMs > 0U)
    {
        pollWork->device->schedulePeriodicPoll(K_MSEC(pollMs));
    }
}

void InsuBoxPowerDevice::pgIrqHandler(const struct device *port, struct gpio_callback *cb, gpio_port_pins_t pins)
{
    (void)port;
    (void)pins;
    if (cb == nullptr)
    {
        return;
    }
    PgCallback *wrapper = CONTAINER_OF(cb, PgCallback, cb);
    if (wrapper->device != nullptr)
    {
        wrapper->device->rescheduleIrqPoll(K_MSEC(USB_IRQ_DEBOUNCE_MS));
    }
}
