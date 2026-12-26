#include <power/VirtualPowerDevice.h>

int VirtualPowerDevice::init(IPowerCallback &callback)
{
    PowerSample sample{};
    sample.batteryMv = DEFAULT_BATTERY_MV;
    sample.batteryValid = true;
    sample.powerGood = false;
    sample.charging = false;
    sample.usbConnected = false;
    callback.onPowerSample(sample);
    return 0;
}
