#ifndef POWER_SERVICE_H
#define POWER_SERVICE_H

#include <events/EventDispatcher.h>
#include <power/PowerServiceMessages.h>
#include <zephyr/kernel.h>

#include <cstdint>

class IPowerDevice;

struct PowerThresholds
{
    uint16_t lowAssertMv{3450U};
    uint16_t lowClearMv{3550U};
    uint16_t criticalAssertMv{3200U};
    uint16_t criticalClearMv{3350U};
    uint8_t debounceSamples{3U};
    uint32_t pollIntervalMs{30000U};
};

/**
 * @brief Service monitoring battery state, charger status, and USB wear-interlock via `EventDispatcher`.
 */
class PowerService
{
public:
    /**
     * @brief Construct PowerService using the Kconfig-selected hardware or virtual power device.
     *
     * @param dispatcher Event dispatcher used to publish power and USB interlock events.
     * @param thresholds Optional voltage hysteresis and polling thresholds.
     * @param workQueue Zephyr workqueue used for periodic polling and deferred IRQ sampling.
     */
    explicit PowerService(EventDispatcher &dispatcher, const PowerThresholds &thresholds = PowerThresholds{},
                          struct k_work_q &workQueue = k_sys_work_q);

    /**
     * @brief Construct PowerService with an explicitly injected `IPowerDevice` (for unit testing).
     *
     * @param dispatcher Event dispatcher used to publish power and USB interlock events.
     * @param device Concrete or mock power device implementation.
     * @param thresholds Optional voltage hysteresis and polling thresholds.
     * @param workQueue Zephyr workqueue used for periodic polling and deferred IRQ sampling.
     */
    PowerService(EventDispatcher &dispatcher, IPowerDevice &device,
                 const PowerThresholds &thresholds = PowerThresholds{}, struct k_work_q &workQueue = k_sys_work_q);

    /**
     * @brief Destroy PowerService, cancelling pending polling work and detaching device callbacks.
     */
    ~PowerService();

    /**
     * @brief Initialize the power device, perform an initial sample, and start periodic polling.
     *
     * @return 0 on success, or a negative `errno` code if device initialization fails.
     */
    int init();

    /**
     * @brief Trigger an immediate synchronous poll of the power device and publish any state changes.
     *
     * @return 0 on success, or a negative `errno` code if the device read fails.
     */
    int pollOnce();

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
    struct PollWork
    {
        PowerService *service;
        struct k_work_delayable work;
    };

    EventDispatcher &mDispatcher;
    IPowerDevice &mDevice;
    PowerThresholds mThresholds;
    struct k_work_q &mWorkQueue;
    mutable struct k_mutex mMutex = {};
    PollWork mPollWork = {};

    bool mInitialized = false;
    bool mHasPublishedStatus = false;
    bool mHasPublishedUsb = false;
    BatteryStatus mLastStatus{};
    uint8_t mLowConsecutiveCount = 0U;
    uint8_t mCriticalConsecutiveCount = 0U;
    uint8_t mRecoveryConsecutiveCount = 0U;

    BatteryLevel evaluateNextLevelLocked(uint16_t voltageMv);
    void schedulePoll(k_timeout_t delay);
    static void pollWorkHandler(struct k_work *work);
    static void deviceStateChangeHandler(void *ctx);
    static IPowerDevice &getDefaultDevice();
};

#endif // POWER_SERVICE_H
