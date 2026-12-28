
#include "bt_bas/bt_bas.h"
#include "bt_cts/bt_cts.h"
#include <control/ControlService.h>
#include <control/IdsEnums.h>
#include <power/PowerServiceMessages.h>
#include <pump/PumpServiceMessages.h>

#define LOG_LEVEL LOG_LEVEL_DBG
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_control_service);

ControlService::ControlService(EventDispatcher &dispatcher) : ControlService(dispatcher, getInsulinDeliveryDevice()) {}

ControlService::ControlService(EventDispatcher &dispatcher, IInsulinDeliveryDevice &insulinDeliveryDevice)
    : mDispatcher(dispatcher), mInsulinDeliveryDevice(insulinDeliveryDevice)
{
    LOG_DBG("ControlService constructor");

    bool ok = mDispatcher.subscribe<PumpStatus>(
        [this](const PumpStatus &status) { mInsulinDeliveryDevice.onIddStatusUpdated(status); });
    ok = mDispatcher.subscribe<PumpTherapySnapshot>([this](const PumpTherapySnapshot &snapshot) {
        mInsulinDeliveryDevice.onTherapySnapshot(snapshot);
        bt_cts::update(snapshot.timeZone);
    }) && ok;
    ok = mDispatcher.subscribe<PumpAnnunciationStatus>([this](const PumpAnnunciationStatus &status) {
        mInsulinDeliveryDevice.onIddAnnunciationStatusUpdated(status.annunciation, status.cancel);
    }) && ok;
    ok = mDispatcher.subscribe<AlarmAcknowledge>([this](const AlarmAcknowledge &ack) {
        mInsulinDeliveryDevice.onAlarmAcknowledged(ack.annunciation);
    }) && ok;
    ok = mDispatcher.subscribe<BatteryStatus>([](const BatteryStatus &status) { bt_bas::update(status); }) && ok;
    if (!ok)
    {
        LOG_ERR("ControlService failed to subscribe to all events");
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
