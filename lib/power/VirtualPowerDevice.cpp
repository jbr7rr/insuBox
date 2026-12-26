#include <power/VirtualPowerDevice.h>

int VirtualPowerDevice::init(IPowerCallback &callback)
{
    BatteryStatus status{};
    status.voltageMv = DEFAULT_BATTERY_MV;
    status.socPercent = 60U;
    status.level = BatteryLevel::NORMAL;
    status.chargeState = ChargeState::DISCHARGING;
    status.usbConnected = false;
    status.batteryValid = true;
    callback.onBatteryStatus(status);
    return 0;
}
