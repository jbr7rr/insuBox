#include <dfu/DfuService.h>

#include "DfuTransport.h"

#include <cerrno>
#include <zephyr/logging/log.h>
#ifdef CONFIG_BOOTLOADER_MCUBOOT
#include <zephyr/dfu/mcuboot.h>
#endif

LOG_MODULE_REGISTER(ib_dfu_service, CONFIG_IB_DFU_LOG_LEVEL);

DfuService::DfuService(EventDispatcher &dispatcher) : mDispatcher(dispatcher) {}

int DfuService::init()
{
    {
        utils::lock_guard<utils::mutex> lock(mMutex);
        if (mInitialized)
        {
            return 0;
        }
        mInitialized = true;
    }

    const bool subEnter = mDispatcher.subscribe<EnterUpdateModeRequest>(
        [this](const EnterUpdateModeRequest &request) { onEnterUpdateModeRequest(request); });
    const bool subRetract =
        mDispatcher.subscribe<RetractRequest>([this](const RetractRequest &request) { onRetractRequest(request); });
    const bool subPumpStatus =
        mDispatcher.subscribe<PumpStatus>([this](const PumpStatus &status) { onPumpStatus(status); });
    const bool subBolus = mDispatcher.subscribe<BolusProgressUpdate>(
        [this](const BolusProgressUpdate &update) { onBolusProgress(update); });
    const bool subSnapshot = mDispatcher.subscribe<PumpTherapySnapshot>(
        [this](const PumpTherapySnapshot &snapshot) { onPumpTherapySnapshot(snapshot); });
    const bool subUsb = mDispatcher.subscribe<UsbConnectionStateChanged>(
        [this](const UsbConnectionStateChanged &event) { onUsbConnectionStateChanged(event); });

    if (!subEnter || !subRetract || !subPumpStatus || !subBolus || !subSnapshot || !subUsb)
    {
        LOG_ERR("Failed to subscribe DfuService to system events");
        return -ENOMEM;
    }

    mDispatcher.dispatch<RequestPumpState>({});

#ifdef CONFIG_IB_DEBUG_USB_DFU_AUTO
    LOG_WRN("CONFIG_IB_DEBUG_USB_DFU_AUTO enabled (BENCH ONLY): starting USB-C DFU at boot");
    return enableTransport(false);
#else
    return 0;
#endif
}

int DfuService::enterUpdateMode()
{
    {
        utils::lock_guard<utils::mutex> lock(mMutex);
        if (mUpdateModeActive)
        {
            return 0;
        }
        if (!mHasPumpState || mDeliveryActive || !mUsbConnected)
        {
            LOG_WRN("Refusing USB-C update mode (known=%d delivery=%d usb=%d)", mHasPumpState ? 1 : 0,
                    mDeliveryActive ? 1 : 0, mUsbConnected ? 1 : 0);
            mDispatcher.dispatch<UpdateModeStatusEvent>({false, true});
            return -EBUSY;
        }
    }

    return enableTransport(true);
}

int DfuService::enableTransport(bool enforceSafetyGate)
{
    const int rc = ib_dfu_transport_enable();
    if (rc != 0)
    {
        LOG_ERR("Failed to enable USB-C DFU transport: %d", rc);
        mDispatcher.dispatch<UpdateModeStatusEvent>({false, true});
        return rc;
    }

    bool gateViolated = false;
    {
        utils::lock_guard<utils::mutex> lock(mMutex);
        if (enforceSafetyGate && (!mHasPumpState || mDeliveryActive || !mUsbConnected))
        {
            gateViolated = true;
        }
        else
        {
            mUpdateModeActive = true;
        }
    }

    if (gateViolated)
    {
        LOG_WRN("USB-C unplugged or pump motion started during DFU enable; disabling transport");
        const int disableRc = ib_dfu_transport_disable();
        if (disableRc != 0)
        {
            LOG_ERR("Failed to disable USB-C DFU transport during rollback: %d", disableRc);
            {
                utils::lock_guard<utils::mutex> lock(mMutex);
                mUpdateModeActive = true;
            }
            mDispatcher.dispatch<UpdateModeStatusEvent>({true, true});
            return disableRc;
        }
        mDispatcher.dispatch<UpdateModeStatusEvent>({false, true});
        return -EBUSY;
    }

    LOG_INF("USB-C firmware update mode enabled");
    mDispatcher.dispatch<UpdateModeStatusEvent>({true, false});
    return 0;
}

void DfuService::exitUpdateModeIfActive()
{
#ifndef CONFIG_IB_DEBUG_USB_DFU_AUTO
    bool isActive = false;
    {
        utils::lock_guard<utils::mutex> lock(mMutex);
        isActive = mUpdateModeActive;
    }

    if (!isActive)
    {
        return;
    }

    const int rc = ib_dfu_transport_disable();
    if (rc != 0)
    {
        LOG_ERR("Failed to disable USB-C DFU transport: %d (keeping active state)", rc);
        mDispatcher.dispatch<UpdateModeStatusEvent>({true, true});
        return;
    }

    {
        utils::lock_guard<utils::mutex> lock(mMutex);
        mUpdateModeActive = false;
    }

    LOG_INF("Ended USB-C firmware update mode and disabled transport");
    mDispatcher.dispatch<UpdateModeStatusEvent>({false, false});
#endif
}

int DfuService::confirmBootImage(bool systemHealthy)
{
    if (!systemHealthy)
    {
        LOG_ERR("Withholding MCUboot image confirmation due to startup failure");
        return -EPERM;
    }

#ifdef CONFIG_BOOTLOADER_MCUBOOT
    if (boot_is_img_confirmed())
    {
        return 0;
    }

    const int rc = boot_write_img_confirmed();
    if (rc != 0)
    {
        LOG_ERR("Failed to confirm MCUboot image: %d", rc);
        return rc;
    }

    LOG_INF("Confirmed running MCUboot image");
#endif
    return 0;
}

bool DfuService::isUpdateModeActive() const
{
    utils::lock_guard<utils::mutex> lock(mMutex);
    return mUpdateModeActive;
}

void DfuService::onEnterUpdateModeRequest(const EnterUpdateModeRequest &request)
{
    (void)request;
    (void)enterUpdateMode();
}

void DfuService::onRetractRequest(const RetractRequest &request)
{
    (void)request;
    exitUpdateModeIfActive();
}

void DfuService::onPumpStatus(const PumpStatus &status)
{
    bool shouldExit = false;
    {
        utils::lock_guard<utils::mutex> lock(mMutex);
        if (status.operationalState.has_value())
        {
            const OperationalState op = status.operationalState.value();
            mDeliveryActive = (op == OperationalState::PRIMING || op == OperationalState::PREPARING);
            shouldExit = mDeliveryActive;
        }
    }
    if (shouldExit)
    {
        exitUpdateModeIfActive();
    }
}

void DfuService::onBolusProgress(const BolusProgressUpdate &update)
{
    {
        utils::lock_guard<utils::mutex> lock(mMutex);
        mDeliveryActive = !update.completed;
    }
    if (!update.completed)
    {
        exitUpdateModeIfActive();
    }
}

void DfuService::onPumpTherapySnapshot(const PumpTherapySnapshot &snapshot)
{
    bool shouldExit = false;
    {
        utils::lock_guard<utils::mutex> lock(mMutex);
        mHasPumpState = true;
        mUsbConnected = snapshot.usbConnected;
        mDeliveryActive =
            (snapshot.activeMode != PumpActiveMode::IDLE && snapshot.activeMode != PumpActiveMode::FAULT_LOCKOUT);
        shouldExit = (!mUsbConnected || mDeliveryActive);
    }
    if (shouldExit)
    {
        exitUpdateModeIfActive();
    }
}

void DfuService::onUsbConnectionStateChanged(const UsbConnectionStateChanged &event)
{
    {
        utils::lock_guard<utils::mutex> lock(mMutex);
        mUsbConnected = event.connected;
    }
    if (!event.connected)
    {
        exitUpdateModeIfActive();
    }
}
