#ifndef POWER_SERVICE_H
#define POWER_SERVICE_H

#include <events/EventDispatcher.h>
#include <power/IPowerDevice.h>
#include <power/PowerServiceMessages.h>
#include <zephyr/kernel.h>

/**
 * @brief Event-driven service coordinating battery status, annunciations, and USB wear-interlock.
 *
 * @details All hardware-specific sensing, battery-chemistry SoC curves, voltage hysteresis,
 * interrupts, and polling schedules live in `IPowerDevice`. `PowerService` receives normalized
 * `BatteryStatus` updates via `IPowerCallback::onBatteryStatus()` and dispatches system events
 * over `EventDispatcher`.
 */
class PowerService : public IPowerCallback
{
public:
    /**
     * @brief Construct PowerService using the Kconfig-selected hardware or virtual power device.
     *
     * @param dispatcher Event dispatcher used to publish power and USB interlock events.
     */
    explicit PowerService(EventDispatcher &dispatcher);

    /**
     * @brief Construct PowerService with an explicitly injected `IPowerDevice` (for unit testing).
     *
     * @param dispatcher Event dispatcher used to publish power and USB interlock events.
     * @param device Concrete or mock power device implementation.
     */
    PowerService(EventDispatcher &dispatcher, IPowerDevice &device);

    /**
     * @brief Destroy PowerService and stop the underlying power device.
     */
    ~PowerService() override;

    /**
     * @brief Initialize the power device so it begins reporting `BatteryStatus` updates.
     *
     * @return 0 on success, or a negative `errno` code if device initialization fails.
     */
    int init();

    /**
     * @brief Handle an updated `BatteryStatus` pushed by `IPowerDevice`.
     *
     * @param status Normalized battery, charger, and USB status snapshot.
     */
    void onBatteryStatus(const BatteryStatus &status) override;

    /**
     * @brief Return the most recently observed battery and charger status.
     *
     * @return Latest `BatteryStatus` snapshot.
     */
    BatteryStatus getLastStatus() const;

private:
    EventDispatcher &mDispatcher;
    IPowerDevice &mDevice;
    mutable struct k_mutex mMutex = {};

    bool mInitialized = false;
    bool mHasPublishedStatus = false;
    bool mHasPublishedUsb = false;
    bool mLowAnnunciationActive = false;
    bool mCriticalAnnunciationActive = false;
    BatteryStatus mLastStatus{};

    static IPowerDevice &getDefaultDevice();
};

#endif // POWER_SERVICE_H
