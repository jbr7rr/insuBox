#ifndef I_POWER_DEVICE_H
#define I_POWER_DEVICE_H

#include <power/PowerServiceMessages.h>

/**
 * @brief Callback interface invoked by an `IPowerDevice` whenever updated battery/charger/USB status is available.
 */
class IPowerCallback
{
public:
    /**
     * @brief Virtual destructor.
     */
    virtual ~IPowerCallback() = default;

    /**
     * @brief Handle an updated `BatteryStatus` reported by the underlying power device.
     *
     * @param status Hardware-independent battery, charger, and USB status snapshot.
     */
    virtual void onBatteryStatus(const BatteryStatus &status) = 0;
};

/**
 * @brief Hardware abstraction interface for battery, charger, and USB power monitoring.
 *
 * @details Concrete implementations own all hardware-specific sensing, chemistry curves, voltage
 * hysteresis, interrupts, and polling schedules, pushing normalized `BatteryStatus` updates to
 * `PowerService` via `IPowerCallback::onBatteryStatus()`.
 */
class IPowerDevice
{
public:
    /**
     * @brief Virtual destructor.
     */
    virtual ~IPowerDevice() = default;

    /**
     * @brief Initialize power-sensing peripherals, emit an initial status, and start device-owned monitoring.
     *
     * @param callback Callback receiver invoked on initial status, periodic polls, and hardware state changes.
     * @return 0 on success, or a negative `errno` code on failure.
     */
    virtual int init(IPowerCallback &callback) = 0;

    /**
     * @brief Stop device-owned polling/interrupts and release resources acquired during `init()`.
     */
    virtual void deinit() {}
};

#endif // I_POWER_DEVICE_H
