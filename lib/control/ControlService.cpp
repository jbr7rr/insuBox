#include "bt_bas/bt_bas.h"
#include "bt_cts/bt_cts.h"
#include <ble/BleServiceMessages.h>
#include <control/ControlService.h>
#ifdef CONFIG_IB_SHELL
#include <control/ControlServiceMessages.h>
#endif
#include <power/PowerServiceMessages.h>
#include <pump/PumpServiceMessages.h>

#define LOG_LEVEL LOG_LEVEL_DBG
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_control_service);

ControlService::ControlService(EventDispatcher &dispatcher) : mDispatcher(dispatcher)
{
    LOG_DBG("ControlService constructor");

    bool ok = mDispatcher.subscribe<PumpTherapySnapshot>([this](const PumpTherapySnapshot &snapshot) {
        mInsulinDeliveryDevice.onTherapySnapshot(snapshot);
        bt_cts::update(snapshot.timeZone);
    });
    ok = mDispatcher.subscribe<RequestAnswer>([this](const RequestAnswer &answer) {
        mInsulinDeliveryDevice.onRequestAnswer(answer);
    }) && ok;
    ok = mDispatcher.subscribe<BasalTemplateView>([this](const BasalTemplateView &view) {
        mInsulinDeliveryDevice.onBasalTemplateView(view);
    }) && ok;
    ok = mDispatcher.subscribe<BolusProgressUpdate>([this](const BolusProgressUpdate &update) {
        mInsulinDeliveryDevice.onBolusProgress(update);
    }) && ok;
    ok = mDispatcher.subscribe<HistoryPage>([this](const HistoryPage &page) {
        mInsulinDeliveryDevice.onHistoryPage(page);
    }) && ok;
    ok = mDispatcher.subscribe<BtBluetoothStateChanged>([this](const BtBluetoothStateChanged &change) {
        if (change.state == BtState::BT_STATE_DISCONNECTED)
        {
            mInsulinDeliveryDevice.onPhoneDisconnected(change.conn);
        }
    }) && ok;
    ok = mDispatcher.subscribe<BatteryStatus>([](const BatteryStatus &status) { bt_bas::update(status); }) && ok;
    ok = mDispatcher.subscribe<CurrentTimeChanged>([](const CurrentTimeChanged &change) {
        bt_cts::notifyCurrentTime(change.adjustReason);
    }) && ok;
#ifdef CONFIG_IB_SHELL
    ok = mDispatcher.subscribe<SetIddFeaturesOverride>([this](const SetIddFeaturesOverride &override) {
        mInsulinDeliveryDevice.onFeaturesOverride(override.flags);
    }) && ok;
#endif
    if (!ok)
    {
        LOG_ERR("ControlService failed to subscribe to all events");
    }
}

ControlService::~ControlService() {}

void ControlService::init()
{
    LOG_DBG("Initializing ControlService");
    mInsulinDeliveryDevice.init(mDispatcher);
    bt_cts::init(mDispatcher);
}
