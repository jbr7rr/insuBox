#include <power/PowerService.h>

#include <pump/PumpServiceMessages.h>

#ifdef CONFIG_IB_POWER_INSUBOX
#include "insubox/InsuBoxPowerDevice.h"
#elif defined(CONFIG_IB_POWER_VIRTUAL)
#include <power/VirtualPowerDevice.h>
#endif

#include <cstdlib>

#define LOG_LEVEL LOG_LEVEL_INF
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_power_service);

namespace
{
    constexpr uint16_t VOLTAGE_PUBLISH_DELTA_MV = 25U;
} // namespace

PowerService::PowerService(EventDispatcher &dispatcher) : PowerService(dispatcher, getDefaultDevice()) {}

PowerService::PowerService(EventDispatcher &dispatcher, IPowerDevice &device) : mDispatcher(dispatcher), mDevice(device)
{
    const bool ok = mDispatcher.subscribe<RequestPowerState>([this](const RequestPowerState &) {
        BatteryStatus snapshot{};
        bool hasStatus = false;
        {
            utils::lock_guard lock(mMutex);
            hasStatus = mHasPublishedStatus;
            snapshot = mLastStatus;
        }
        if (hasStatus)
        {
            mDispatcher.dispatch(snapshot);
        }
    });
    if (!ok)
    {
        LOG_ERR("PowerService failed to subscribe to RequestPowerState");
    }
}

PowerService::~PowerService()
{
    if (mInitialized)
    {
        mDevice.deinit();
        mInitialized = false;
    }
}

IPowerDevice &PowerService::getDefaultDevice()
{
#ifdef CONFIG_IB_POWER_INSUBOX
    static InsuBoxPowerDevice instance;
    return instance;
#elif defined(CONFIG_IB_POWER_VIRTUAL)
    static VirtualPowerDevice instance;
    return instance;
#else
#error "No PowerService device backend selected (enable CONFIG_IB_POWER_INSUBOX or CONFIG_IB_POWER_VIRTUAL)"
#endif
}

int PowerService::init()
{
#ifdef CONFIG_IB_DEBUG_DISABLE_USB_INTERLOCK
    LOG_WRN("DEBUG BUILD: USB wear-interlock dispatch is DISABLED (CONFIG_IB_DEBUG_DISABLE_USB_INTERLOCK=y)");
#endif
    const int initErr = mDevice.init(*this);
    if (initErr != 0)
    {
        LOG_ERR("Failed to initialize power device: %d", initErr);
        return initErr;
    }

    mInitialized = true;
    return 0;
}

void PowerService::onBatteryStatus(const BatteryStatus &status)
{
    bool publishStatus = false;
    bool publishUsb = false;
    bool usbState = false;
    bool emitLowAnnunciation = false;
    bool cancelLowAnnunciation = false;
    bool emitCriticalAnnunciation = false;
    bool cancelCriticalAnnunciation = false;

    {
        utils::lock_guard lock(mMutex);

        const BatteryStatus prev = mLastStatus;
        const int voltageDelta = std::abs(static_cast<int>(status.voltageMv) - static_cast<int>(prev.voltageMv));
        publishStatus = !mHasPublishedStatus || (status.level != prev.level) ||
                        (status.chargeState != prev.chargeState) || (status.usbConnected != prev.usbConnected) ||
                        (status.socPercent != prev.socPercent) || (status.batteryValid != prev.batteryValid) ||
                        (voltageDelta >= static_cast<int>(VOLTAGE_PUBLISH_DELTA_MV));

        if (!mHasPublishedUsb)
        {
            // Publish initial USB state if connected on boot so PumpService interlock engages immediately.
            publishUsb = status.usbConnected;
            mHasPublishedUsb = true;
        }
        else if (status.usbConnected != prev.usbConnected)
        {
            publishUsb = true;
        }
        usbState = status.usbConnected;

        if (status.level == BatteryLevel::LOW)
        {
            if (mCriticalAnnunciationActive)
            {
                cancelCriticalAnnunciation = true;
                mCriticalAnnunciationActive = false;
            }
            if (!mLowAnnunciationActive)
            {
                emitLowAnnunciation = true;
                mLowAnnunciationActive = true;
            }
        }
        else if (status.level == BatteryLevel::CRITICAL)
        {
            if (!mCriticalAnnunciationActive)
            {
                emitCriticalAnnunciation = true;
                mCriticalAnnunciationActive = true;
            }
        }
        else
        {
            if (mCriticalAnnunciationActive)
            {
                cancelCriticalAnnunciation = true;
                mCriticalAnnunciationActive = false;
            }
            if (mLowAnnunciationActive)
            {
                cancelLowAnnunciation = true;
                mLowAnnunciationActive = false;
            }
        }

        mLastStatus = status;
        mHasPublishedStatus = true;
    }

    if (publishUsb)
    {
#ifdef CONFIG_IB_DEBUG_DISABLE_USB_INTERLOCK
        LOG_WRN("USB connection state changed (%s), but wear-interlock dispatch is disabled by debug config",
                usbState ? "connected" : "disconnected");
#else
        LOG_INF("USB connection state changed: %s", usbState ? "connected" : "disconnected");
        mDispatcher.dispatch(UsbConnectionStateChanged{usbState});
#endif
    }
    if (emitLowAnnunciation)
    {
        mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::BATTERY_LOW, false});
    }
    if (emitCriticalAnnunciation)
    {
        mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::BATTERY_EMPTY, false});
    }
    if (cancelCriticalAnnunciation)
    {
        mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::BATTERY_EMPTY, true});
    }
    if (cancelLowAnnunciation)
    {
        mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::BATTERY_LOW, true});
    }
    if (publishStatus)
    {
        mDispatcher.dispatch(status);
    }
}

BatteryStatus PowerService::getLastStatus() const
{
    utils::lock_guard lock(mMutex);
    return mLastStatus;
}
