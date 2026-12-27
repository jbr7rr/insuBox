#ifndef POWER_SERVICE_MESSAGES_H
#define POWER_SERVICE_MESSAGES_H

#include <cstdint>

enum class BatteryLevel : uint8_t
{
    NORMAL = 0U,
    LOW,
    CRITICAL
};

enum class ChargeState : uint8_t
{
    DISCHARGING = 0U,
    CHARGING,
    CHARGED,
    FAULT
};

struct BatteryStatus
{
    uint16_t voltageMv{0U};
    uint8_t socPercent{0U};
    BatteryLevel level{BatteryLevel::NORMAL};
    ChargeState chargeState{ChargeState::DISCHARGING};
    bool usbConnected{false};
    bool batteryValid{false};
};

struct RequestPowerState
{
};

#endif // POWER_SERVICE_MESSAGES_H
