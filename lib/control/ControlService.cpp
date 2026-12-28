
#include "bt_cts/bt_cts.h"
#include <control/ControlService.h>
#include <control/IdsEnums.h>
#include <pump/PumpService.h>

#define LOG_LEVEL LOG_LEVEL_DBG
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_control_service);

ControlService::ControlService(EventDispatcher &dispatcher) : ControlService(dispatcher, getInsulinDeliveryDevice()) {}

ControlService::ControlService(EventDispatcher &dispatcher, IInsulinDeliveryDevice &insulinDeliveryDevice)
    : mDispatcher(dispatcher), mInsulinDeliveryDevice(insulinDeliveryDevice)
{
    LOG_DBG("ControlService constructor");

    const bool subStatus = mDispatcher.subscribe<PumpStatus>(
        [this](const PumpStatus &status) { this->mInsulinDeliveryDevice.onIddStatusUpdated(status); });
    if (!subStatus)
    {
        LOG_ERR("ControlService failed to subscribe to PumpStatus");
    }
}

ControlService::~ControlService() {}

void ControlService::init()
{
    LOG_DBG("Initializing ControlService");
    mInsulinDeliveryDevice.init();
    bt_cts::init(mDispatcher);
}

IInsulinDeliveryDevice &ControlService::getInsulinDeliveryDevice()
{
    static InsulinDeliveryDevice insulinDeliveryDevice;
    return insulinDeliveryDevice;
}
