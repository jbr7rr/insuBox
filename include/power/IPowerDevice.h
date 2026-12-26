#ifndef I_POWER_DEVICE_H
#define I_POWER_DEVICE_H

#include <cstdint>

struct PowerSample
{
    uint16_t batteryMv{0U};
    bool batteryValid{false};
    bool powerGood{false};
    bool charging{false};
    bool usbConnected{false};
};

/**
 * @brief Callback interface invoked by an `IPowerDevice` whenever new power/charger readings are available.
 */
class IPowerCallback
{
public:
    /**
     * @brief Virtual destructor.
     */
    virtual ~IPowerCallback() = default;

    /**
     * @brief Handle a newly sampled power/battery/USB reading from the underlying device.
     *
     * @param sample Hardware power sample (voltage, validity, charger pins, USB presence).
     */
    virtual void onPowerSample(const PowerSample &sample) = 0;
};

/**
 * @brief Hardware abstraction interface for battery voltage, charger status, and USB presence sensing.
 *
 * @details Concrete implementations own their hardware-specific sampling/polling schedule and GPIO
 * interrupts, pushing updates to `PowerService` via `IPowerCallback::onPowerSample()`.
 */
class IPowerDevice
{
public:
    /**
     * @brief Virtual destructor.
     */
    virtual ~IPowerDevice() = default;

    /**
     * @brief Initialize power-sensing peripherals, emit an initial reading, and start device-owned monitoring.
     *
     * @param callback Callback receiver invoked on initial reading, periodic polls, and hardware state changes.
     * @return 0 on success, or a negative `errno` code on failure.
     */
    virtual int init(IPowerCallback &callback) = 0;

    /**
     * @brief Stop device-owned polling/interrupts and release resources acquired during `init()`.
     */
    virtual void deinit() {}
};

#endif // I_POWER_DEVICE_H
