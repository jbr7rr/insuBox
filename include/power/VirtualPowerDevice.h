#ifndef VIRTUAL_POWER_DEVICE_H
#define VIRTUAL_POWER_DEVICE_H

#include <power/IPowerDevice.h>

/**
 * @brief Virtual power device reporting a nominal 1S battery and controllable USB/charger state.
 */
class VirtualPowerDevice final : public IPowerDevice
{
public:
    static constexpr uint16_t DEFAULT_BATTERY_MV = 3850U;

    int init(StateChangeCallback onStateChange, void *ctx) override;
    int readSample(PowerSample &sample) override;

private:
    StateChangeCallback mCallback = nullptr;
    void *mCallbackCtx = nullptr;
};

#endif // VIRTUAL_POWER_DEVICE_H
