#ifndef INSUBOX_POWER_DEVICE_H
#define INSUBOX_POWER_DEVICE_H

#include <power/IPowerDevice.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>

#include <cstdint>

struct InsuBoxBatteryThresholds
{
    uint16_t lowAssertMv{3450U};
    uint16_t lowClearMv{3550U};
    uint16_t criticalAssertMv{3200U};
    uint16_t criticalClearMv{3350U};
    uint8_t debounceSamples{3U};
};

/**
 * @brief Hardware power-sensing backend owning 1S 18650 SoC/hysteresis, `BQ24074` status decoding,
 * periodic SAADC polling, and `CHRG_PG` edge interrupts.
 */
class InsuBoxPowerDevice final : public IPowerDevice
{
public:
    static constexpr uint32_t DEFAULT_POLL_INTERVAL_MS = 30000U;
    static constexpr uint32_t PG_FALLBACK_POLL_INTERVAL_MS = 200U;
    static constexpr uint32_t USB_IRQ_DEBOUNCE_MS = 50U;

    explicit InsuBoxPowerDevice(uint32_t pollIntervalMs = DEFAULT_POLL_INTERVAL_MS,
                                const InsuBoxBatteryThresholds &thresholds = InsuBoxBatteryThresholds{},
                                struct k_work_q &workQueue = k_sys_work_q);
    ~InsuBoxPowerDevice() override;

    int init(IPowerCallback &callback) override;
    void deinit() override;

    /**
     * @brief Estimate 1S Li-Ion 18650 state of charge (0..100%) from open-circuit voltage in mV.
     *
     * @param voltageMv Battery terminal voltage in millivolts.
     * @return Estimated state of charge percentage (0..100).
     */
    static uint8_t estimateSocPercent(uint16_t voltageMv);

    /**
     * @brief Decode `BQ24074`/`MCP73833` charger state from `PGOOD` and `CHG` active flags.
     *
     * @param powerGood True when external power is valid (`PGOOD` active).
     * @param charging True when charger is actively charging (`CHG` active).
     * @return Decoded `ChargeState`.
     */
    static ChargeState decodeChargeState(bool powerGood, bool charging);

    /**
     * @brief Evaluate the next `BatteryLevel` with 1S 18650 hysteresis and consecutive-sample droop filtering.
     *
     * @param voltageMv Measured battery voltage in millivolts.
     * @return Updated `BatteryLevel`.
     */
    BatteryLevel evaluateNextLevel(uint16_t voltageMv);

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
    InsuBoxBatteryThresholds mThresholds{};
    struct k_work_q &mWorkQueue;
    IPowerCallback *mCallback = nullptr;
    PgCallback mPgCb = {};
    PollWork mPollWork = {};
    bool mInitialized = false;
    bool mPgInputReady = false;
    bool mPgIrqReady = false;
    bool mStatReady = false;
    bool mAdcReady = false;

    BatteryStatus mLastStatus{};
    uint8_t mLowConsecutiveCount = 0U;
    uint8_t mCriticalConsecutiveCount = 0U;
    uint8_t mRecoveryConsecutiveCount = 0U;

    uint32_t effectivePollIntervalMs() const;
    int readBatteryVoltageMv(uint16_t &voltageMv);
    int sampleAndNotify();
    void schedulePeriodicPoll(k_timeout_t delay);
    void rescheduleIrqPoll(k_timeout_t delay);

    static void pollWorkHandler(struct k_work *work);
    static void pgIrqHandler(const struct device *port, struct gpio_callback *cb, gpio_port_pins_t pins);
};

#endif // INSUBOX_POWER_DEVICE_H
