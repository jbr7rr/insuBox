#ifndef VIRTUAL_POWER_DEVICE_H
#define VIRTUAL_POWER_DEVICE_H

#include <power/IPowerDevice.h>

/**
 * @brief Virtual power device reporting a nominal 1S battery with USB disconnected.
 */
class VirtualPowerDevice final : public IPowerDevice
{
public:
    static constexpr uint16_t DEFAULT_BATTERY_MV = 3850U;

    int init(IPowerCallback &callback) override;
};

#endif // VIRTUAL_POWER_DEVICE_H
