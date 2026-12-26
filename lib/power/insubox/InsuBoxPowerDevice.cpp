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
    constexpr bool HAS_CHRG_PG = true;
#else
    constexpr bool HAS_CHRG_PG = false;
#endif

#if DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(chrg_stat))
    const struct gpio_dt_spec sChrgStatPin = GPIO_DT_SPEC_GET(DT_ALIAS(chrg_stat), gpios);
    constexpr bool HAS_CHRG_STAT = true;
#elif DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(chrg_stat1))
    const struct gpio_dt_spec sChrgStatPin = GPIO_DT_SPEC_GET(DT_ALIAS(chrg_stat1), gpios);
    constexpr bool HAS_CHRG_STAT = true;
#else
    constexpr bool HAS_CHRG_STAT = false;
#endif

#if defined(CONFIG_ADC) && DT_NODE_HAS_PROP(DT_PATH(zephyr_user), io_channels)
    const struct adc_dt_spec sBatAdc = ADC_DT_SPEC_GET_BY_IDX(DT_PATH(zephyr_user), 0);
    constexpr bool HAS_BAT_ADC = true;
    constexpr uint8_t ADC_SAMPLE_COUNT = 4U;
#else
    constexpr bool HAS_BAT_ADC = false;
#endif
} // namespace

InsuBoxPowerDevice::~InsuBoxPowerDevice()
{
    deinit();
}

int InsuBoxPowerDevice::init(StateChangeCallback onStateChange, void *ctx)
{
    mCallback = onStateChange;
    mCallbackCtx = ctx;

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

int InsuBoxPowerDevice::readSample(PowerSample &sample)
{
    if (!mInitialized)
    {
        return -ENODEV;
    }

    sample = PowerSample{};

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

    return 0;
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
    if (wrapper->device != nullptr && wrapper->device->mCallback != nullptr)
    {
        wrapper->device->mCallback(wrapper->device->mCallbackCtx);
    }
}
