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

InsuBoxPowerDevice::InsuBoxPowerDevice(uint32_t pollIntervalMs, struct k_work_q &workQueue)
    : mPollIntervalMs(pollIntervalMs), mWorkQueue(workQueue)
{
    mPollWork.device = this;
    k_work_init_delayable(&mPollWork.work, pollWorkHandler);
}

InsuBoxPowerDevice::~InsuBoxPowerDevice()
{
    deinit();
}

int InsuBoxPowerDevice::init(IPowerCallback &callback)
{
    mCallback = &callback;

#if DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(chrg_pg))
    if (gpio_is_ready_dt(&sChrgPgPin))
    {
        int err = gpio_pin_configure_dt(&sChrgPgPin, GPIO_INPUT);
        if (err == 0)
        {
            mPgCb.device = this;
            gpio_init_callback(&mPgCb.cb, pgIrqHandler, BIT(sChrgPgPin.pin));
            err = gpio_add_callback_dt(&sChrgPgPin, &mPgCb.cb);
        }
        if (err == 0)
        {
            err = gpio_pin_interrupt_configure_dt(&sChrgPgPin, GPIO_INT_EDGE_BOTH);
        }
        if (err == 0)
        {
            mPgReady = true;
        }
        else
        {
            LOG_WRN("Failed to configure CHRG_PG GPIO/IRQ: %d", err);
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
    LOG_INF("InsuBoxPowerDevice initialized (pg=%d, stat=%d, adc=%d)", mPgReady ? 1 : 0, mStatReady ? 1 : 0,
            mAdcReady ? 1 : 0);

    const int sampleErr = sampleAndNotify();
    if (sampleErr != 0)
    {
        LOG_WRN("Initial hardware power sample failed: %d", sampleErr);
    }

    if (mPollIntervalMs > 0U)
    {
        schedulePoll(K_MSEC(mPollIntervalMs));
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
    if (mPgReady)
    {
        (void)gpio_pin_interrupt_configure_dt(&sChrgPgPin, GPIO_INT_DISABLE);
        (void)gpio_remove_callback_dt(&sChrgPgPin, &mPgCb.cb);
    }
#endif

    struct k_work_sync sync = {};
    (void)k_work_cancel_delayable_sync(&mPollWork.work, &sync);

    mCallback = nullptr;
    mPgReady = false;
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

    PowerSample sample{};

#if DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(chrg_pg))
    if (mPgReady)
    {
        const int pgVal = gpio_pin_get_dt(&sChrgPgPin);
        if (pgVal < 0)
        {
            return pgVal;
        }
        sample.powerGood = (pgVal > 0);
        sample.usbConnected = sample.powerGood;
    }
#endif

#if DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(chrg_stat)) || DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(chrg_stat1))
    if (mStatReady)
    {
        const int statVal = gpio_pin_get_dt(&sChrgStatPin);
        if (statVal < 0)
        {
            return statVal;
        }
        sample.charging = (statVal > 0);
    }
#endif

    if (HAS_BAT_ADC && mAdcReady)
    {
        uint16_t voltageMv = 0U;
        const int adcErr = readBatteryVoltageMv(voltageMv);
        if (adcErr == 0)
        {
            sample.batteryMv = voltageMv;
            sample.batteryValid = true;
        }
        else
        {
            LOG_WRN("BAT_MEAS ADC read failed: %d", adcErr);
        }
    }

    mCallback->onPowerSample(sample);
    return 0;
}

void InsuBoxPowerDevice::schedulePoll(k_timeout_t delay)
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
    if (pollWork->device->mPollIntervalMs > 0U)
    {
        pollWork->device->schedulePoll(K_MSEC(pollWork->device->mPollIntervalMs));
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
        wrapper->device->schedulePoll(K_MSEC(USB_IRQ_DEBOUNCE_MS));
    }
}
