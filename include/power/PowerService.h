#ifndef POWER_SERVICE_H
#define POWER_SERVICE_H

#include <events/EventDispatcher.h>
#include <power/IPowerDevice.h>
#include <power/PowerServiceMessages.h>
#include <zephyr/kernel.h>

#include <cstdint>

struct PowerThresholds
{
    uint16_t lowAssertMv{3450U};
    uint16_t lowClearMv{3550U};
    uint16_t criticalAssertMv{3200U};
    uint16_t criticalClearMv{3350U};
    uint8_t debounceSamples{3U};
};

/**
 * @brief Event-driven service monitoring battery state, charger status, and USB wear-interlock.
 *
 * @details Device-specific polling and interrupt scheduling live in `IPowerDevice`; `PowerService`
 * receives samples via `IPowerCallback::onPowerSample()`, evaluates SoC/hysteresis/annunciations,
 * and dispatches events over `EventDispatcher`.
 */
class PowerService : public IPowerCallback
{
public:
    /**
     * @brief Construct PowerService using the Kconfig-selected hardware or virtual power device.
     *
     * @param dispatcher Event dispatcher used to publish power and USB interlock events.
     * @param thresholds Optional voltage hysteresis and droop-filter thresholds.
     */
    explicit PowerService(EventDispatcher &dispatcher, const PowerThresholds &thresholds = PowerThresholds{});

    /**
     * @brief Construct PowerService with an explicitly injected `IPowerDevice` (for unit testing).
     *
     * @param dispatcher Event dispatcher used to publish power and USB interlock events.
     * @param device Concrete or mock power device implementation.
     * @param thresholds Optional voltage hysteresis and droop-filter thresholds.
     */
    PowerService(EventDispatcher &dispatcher, IPowerDevice &device,
                 const PowerThresholds &thresholds = PowerThresholds{});

    /**
     * @brief Destroy PowerService and stop the underlying power device.
     */
    ~PowerService() override;

    /**
     * @brief Initialize the power device so it begins emitting power samples.
     *
     * @return 0 on success, or a negative `errno` code if device initialization fails.
     */
    int init();

    /**
     * @brief Process a newly sampled reading pushed by `IPowerDevice`.
     *
     * @param sample Hardware power sample.
     */
    void onPowerSample(const PowerSample &sample) override;

    /**
     * @brief Return the most recently observed battery and charger status.
     *
     * @return Latest `BatteryStatus` snapshot.
     */
    BatteryStatus getLastStatus() const;

    /**
     * @brief Estimate 1S Li-Ion 18650 state of charge (0..100%) from open-circuit voltage in mV.
     *
     * @param voltageMv Battery terminal voltage in millivolts.
     * @return Estimated state of charge percentage (0..100).
     */
    static uint8_t estimateSocPercent(uint16_t voltageMv);

    /**
     * @brief Decode charger status from `PGOOD` and `CHG` active flags.
     *
     * @param powerGood True when external power is valid (`PGOOD` active).
     * @param charging True when charger is actively charging (`CHG` active).
     * @return Decoded `ChargeState`.
     */
    static ChargeState decodeChargeState(bool powerGood, bool charging);

private:
    EventDispatcher &mDispatcher;
    IPowerDevice &mDevice;
    PowerThresholds mThresholds;
    mutable struct k_mutex mMutex = {};

    bool mInitialized = false;
    bool mHasPublishedStatus = false;
    bool mHasPublishedUsb = false;
    BatteryStatus mLastStatus{};
    uint8_t mLowConsecutiveCount = 0U;
    uint8_t mCriticalConsecutiveCount = 0U;
    uint8_t mRecoveryConsecutiveCount = 0U;

    BatteryLevel evaluateNextLevelLocked(uint16_t voltageMv);
    static IPowerDevice &getDefaultDevice();
};

#endif // POWER_SERVICE_H
