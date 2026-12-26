#ifndef INSUBOX_POWER_DEVICE_H
#define INSUBOX_POWER_DEVICE_H

#include <power/IPowerDevice.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>

/**
 * @brief Hardware power-sensing backend owning periodic SAADC polling and `CHRG_PG` edge interrupts.
 */
class InsuBoxPowerDevice final : public IPowerDevice
{
public:
    static constexpr uint32_t DEFAULT_POLL_INTERVAL_MS = 30000U;
    static constexpr uint32_t USB_IRQ_DEBOUNCE_MS = 50U;

    explicit InsuBoxPowerDevice(uint32_t pollIntervalMs = DEFAULT_POLL_INTERVAL_MS,
                                struct k_work_q &workQueue = k_sys_work_q);
    ~InsuBoxPowerDevice() override;

    int init(IPowerCallback &callback) override;
    void deinit() override;

private:
    struct PgCallback
    {
        InsuBoxPowerDevice *device;
        struct gpio_callback cb;
    };

    struct PollWork
    {
        InsuBoxPowerDevice *device;
        struct k_work_delayable work;
    };

    uint32_t mPollIntervalMs = DEFAULT_POLL_INTERVAL_MS;
    struct k_work_q &mWorkQueue;
    IPowerCallback *mCallback = nullptr;
    PgCallback mPgCb = {};
    PollWork mPollWork = {};
    bool mInitialized = false;
    bool mPgReady = false;
    bool mStatReady = false;
    bool mAdcReady = false;

    int readBatteryVoltageMv(uint16_t &voltageMv);
    int sampleAndNotify();
    void schedulePoll(k_timeout_t delay);

    static void pollWorkHandler(struct k_work *work);
    static void pgIrqHandler(const struct device *port, struct gpio_callback *cb, gpio_port_pins_t pins);
};

#endif // INSUBOX_POWER_DEVICE_H
