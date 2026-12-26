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
 * @brief Hardware abstraction interface for battery voltage, charger status, and USB presence sensing.
 */
class IPowerDevice
{
public:
    using StateChangeCallback = void (*)(void *ctx);

    /**
     * @brief Virtual destructor.
     */
    virtual ~IPowerDevice() = default;

    /**
     * @brief Initialize power-sensing peripherals and register an optional asynchronous change callback.
     *
     * @param onStateChange Callback invoked (possibly from ISR context) when USB/charger state changes.
     * @param ctx Opaque context pointer passed to @p onStateChange.
     * @return 0 on success, or a negative `errno` code on failure.
     */
    virtual int init(StateChangeCallback onStateChange, void *ctx) = 0;

    /**
     * @brief Clean up interrupts and resources acquired during `init()`.
     */
    virtual void deinit() {}

    /**
     * @brief Sample battery voltage, charger status pins, and USB connection state.
     *
     * @param sample Output structure populated with the current hardware readings.
     * @return 0 on success, or a negative `errno` code if sampling failed.
     */
    virtual int readSample(PowerSample &sample) = 0;
};

#endif // I_POWER_DEVICE_H
