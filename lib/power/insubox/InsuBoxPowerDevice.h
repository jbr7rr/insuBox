#ifndef INSUBOX_POWER_DEVICE_H
#define INSUBOX_POWER_DEVICE_H

#include <power/IPowerDevice.h>
#include <zephyr/drivers/gpio.h>

/**
 * @brief Hardware power-sensing backend reading `BAT_MEAS` SAADC and `BQ24074`/`MCP73833` status GPIOs.
 */
class InsuBoxPowerDevice final : public IPowerDevice
{
public:
    InsuBoxPowerDevice() = default;
    ~InsuBoxPowerDevice() override;

    int init(StateChangeCallback onStateChange, void *ctx) override;
    void deinit() override;
    int readSample(PowerSample &sample) override;

private:
    struct PgCallback
    {
        InsuBoxPowerDevice *device;
        struct gpio_callback cb;
    };

    StateChangeCallback mCallback = nullptr;
    void *mCallbackCtx = nullptr;
    PgCallback mPgCb = {};
    bool mInitialized = false;
    bool mPgReady = false;
    bool mStatReady = false;
    bool mAdcReady = false;

    int readBatteryVoltageMv(uint16_t &voltageMv);
    static void pgIrqHandler(const struct device *port, struct gpio_callback *cb, gpio_port_pins_t pins);
};

#endif // INSUBOX_POWER_DEVICE_H
