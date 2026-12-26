#include <power/VirtualPowerDevice.h>

int VirtualPowerDevice::init(StateChangeCallback onStateChange, void *ctx)
{
    mCallback = onStateChange;
    mCallbackCtx = ctx;
    return 0;
}

int VirtualPowerDevice::readSample(PowerSample &sample)
{
    sample.batteryMv = DEFAULT_BATTERY_MV;
    sample.batteryValid = true;
    sample.powerGood = false;
    sample.charging = false;
    sample.usbConnected = false;
    return 0;
}
