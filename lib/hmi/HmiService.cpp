#include <algorithm>
#include <ble/BLEComm.h>
#include <ctime>
#include <dfu/DfuServiceMessages.h>
#include <hmi/HmiService.h>
#include <power/PowerServiceMessages.h>

#ifdef CONFIG_IB_HMI_VIRTUAL
#include <hmi/VirtualHmiDevice.h>
#elif defined(CONFIG_IB_HMI_INSUBOX)
#include <hmi/insubox/InsuBoxHmiDevice.h>
#endif

#define LOG_LEVEL LOG_LEVEL_DBG
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_hmi_service);

k_work_q HmiService::mWorkQueue;

namespace
{
    constexpr RequestId FROM_SCREEN{RequestSource::PUMP_SCREEN, 0U};

    K_MSGQ_DEFINE(bluetoothStateChangeQueue, sizeof(BtBluetoothStateChanged), CONFIG_BT_MAX_CONN, 4);
    K_MSGQ_DEFINE(pairingStateQueue, sizeof(BtPairingStateChanged), 4, 4);
    constexpr uint16_t MIN_DISPLAY_TIMEOUT_SEC = 15U;
    constexpr uint16_t MAX_DISPLAY_TIMEOUT_SEC = 120U;
}

HmiService::HmiService(EventDispatcher &dispatcher) : HmiService(dispatcher, getHmiDevice(*this)) {}

HmiService::HmiService(EventDispatcher &dispatcher, IHmiDevice &hmiDevice)
    : mDispatcher(dispatcher), mHmiDevice(hmiDevice)
{
    LOG_DBG("HmiService constructor");
#ifdef CONFIG_IB_HMI_DISPLAY_TIMEOUT_SEC
    mState.displayTimeoutSec = std::clamp(static_cast<uint16_t>(CONFIG_IB_HMI_DISPLAY_TIMEOUT_SEC),
                                          MIN_DISPLAY_TIMEOUT_SEC, MAX_DISPLAY_TIMEOUT_SEC);
#endif
    mState.updateModeSupported = IS_ENABLED(CONFIG_IB_DFU);

    k_work_queue_init(&mWorkQueue);
    static k_work_queue_config config = {.name = "hmi", .no_yield = false, .essential = true};
    k_work_queue_start(&mWorkQueue, mWorkQueueBuffer, K_THREAD_STACK_SIZEOF(mWorkQueueBuffer), 0, &config);

    mInitTask.service = this;
    k_work_init(&mInitTask.work, [](struct k_work *work) {
        auto *container = CONTAINER_OF(work, SimpleTask, work);
        container->service->mHmiDevice.init();
    });

    mPassKeyDisplayTask.service = this;
    k_work_init(&mPassKeyDisplayTask.work, [](struct k_work *work) {
        auto *container = CONTAINER_OF(work, PassKeyDisplayTask, work);
        container->service->mHmiDevice.onUserBtPairingRequest(container->conn, container->passkey);
    });

    mBolusProgressUpdateTask.service = this;
    k_work_init(&mBolusProgressUpdateTask.work, [](struct k_work *work) {
        auto *container = CONTAINER_OF(work, BolusProgressUpdateTask, work);
        BolusProgressUpdate update{};
        {
            utils::lock_guard lock(container->service->mStateMutex);
            update = container->service->mState.bolusProgress;
        }
        container->service->mHmiDevice.onBolusProgressUpdate(update);
    });

    mStateUpdateTask.service = this;
    k_work_init(&mStateUpdateTask.work, [](struct k_work *work) {
        auto *container = CONTAINER_OF(work, SimpleTask, work);
        const HmiState snapshot = container->service->getState();
        container->service->mHmiDevice.onStateUpdated(snapshot);
    });

    mBtBluetoothStateChangedTask.service = this;
    k_work_init(&mBtBluetoothStateChangedTask.work, [](struct k_work *work) {
        auto *container = CONTAINER_OF(work, SimpleTask, work);
        BtBluetoothStateChanged state;
        int err = k_msgq_get(&bluetoothStateChangeQueue, &state, K_NO_WAIT);
        if (err == -ENOMSG)
        {
            LOG_DBG("No Bluetooth state change message available in queue");
            return;
        }
        else if (err < 0)
        {
            LOG_ERR("Failed to get Bluetooth state change message from queue: %d", err);
            k_work_submit_to_queue(&mWorkQueue, work);
            return;
        }

        container->service->mHmiDevice.onBtBluetoothStateChanged(state.conn, state.state);
        if (k_msgq_num_used_get(&bluetoothStateChangeQueue) > 0)
        {
            k_work_submit_to_queue(&mWorkQueue, work);
        }
    });

    initBtPairingTask();
    subscribeEvents();
}

void HmiService::initBtPairingTask()
{
    mBtPairingStateTask.service = this;
    k_work_init(&mBtPairingStateTask.work, [](struct k_work *work) {
        auto *container = CONTAINER_OF(work, SimpleTask, work);
        BtPairingStateChanged pairing{};
        for (uint32_t i = 0U; i < pairingStateQueue.max_msgs; ++i)
        {
            if (k_msgq_get(&pairingStateQueue, &pairing, K_NO_WAIT) != 0)
            {
                return;
            }
            container->service->mHmiDevice.onBtPairingStateChanged(pairing);
        }
    });
}

void HmiService::subscribeEvents()
{
    bool ok = true;

    ok = mDispatcher.subscribe<BtPassKeyConfirmRequest>([this](const BtPassKeyConfirmRequest &request) {
        if (k_work_busy_get(&mPassKeyDisplayTask.work))
        {
            LOG_ERR("Passkey display task is busy");
            mDispatcher.dispatch<BtPassKeyConfirmResponse>({request.conn, false});
            return;
        }
        this->mPassKeyDisplayTask.conn = request.conn;
        this->mPassKeyDisplayTask.passkey = request.passkey;
        k_work_submit_to_queue(&mWorkQueue, &mPassKeyDisplayTask.work);
    }) && ok;

    ok = mDispatcher.subscribe<BtBluetoothStateChanged>([this](const BtBluetoothStateChanged &state) {
        LOG_DBG("Bluetooth state changed: conn=%p, state=%d", state.conn, static_cast<int>(state.state));
        {
            utils::lock_guard lock(mStateMutex);
            mState.btConnected = (state.state == BtState::BT_STATE_CONNECTED) || (state.otherConnections > 0U);
        }
        k_work_submit_to_queue(&mWorkQueue, &mStateUpdateTask.work);

        if (k_msgq_put(&bluetoothStateChangeQueue, &state, K_NO_WAIT) != 0)
        {
            LOG_ERR("Failed to put Bluetooth state change message in queue");
            k_msgq_purge(&bluetoothStateChangeQueue);
            return;
        }
        k_work_submit_to_queue(&mWorkQueue, &mBtBluetoothStateChangedTask.work);
    }) && ok;

    ok = mDispatcher.subscribe<BtPairingStateChanged>([this](const BtPairingStateChanged &pairing) {
        if (k_msgq_put(&pairingStateQueue, &pairing, K_NO_WAIT) != 0)
        {
            LOG_ERR("Pairing state queue is full, dropping update");
        }
        k_work_submit_to_queue(&mWorkQueue, &mBtPairingStateTask.work);
    }) && ok;

    ok = mDispatcher.subscribe<BolusProgressUpdate>([this](const BolusProgressUpdate &update) {
        {
            utils::lock_guard lock(mStateMutex);
            if (update.kind == DeliveryKind::BOLUS)
            {
                mState.hasBolusProgress = true;
                mState.bolusProgress = update;
                if (update.completed)
                {
                    if (update.deliveredAmount > 0.0f)
                    {
                        mState.hasLastBolus = true;
                        mState.lastBolusUnits = update.deliveredAmount;
                        mState.lastBolusTimestamp =
                            (update.deliveredTimestamp > 0) ? update.deliveredTimestamp : update.requestedTimestamp;
                    }
                    if (update.requestedAmount > 0.0f && (update.deliveredAmount + 0.005f) < update.requestedAmount)
                    {
                        mState.lastCanceledBolus.requestedUnits = update.requestedAmount;
                        mState.lastCanceledBolus.deliveredUnits = update.deliveredAmount;
                        ++mState.lastCanceledBolus.sequence;
                    }
                }
            }
        }
        if (update.kind == DeliveryKind::BOLUS)
        {
            k_work_submit_to_queue(&mWorkQueue, &mBolusProgressUpdateTask.work);
            k_work_submit_to_queue(&mWorkQueue, &mStateUpdateTask.work);
        }
    }) && ok;

    ok = mDispatcher.subscribe<PumpTherapySnapshot>([this](const PumpTherapySnapshot &snapshot) {
        bool phoneActed = false;
        {
            utils::lock_guard lock(mStateMutex);
            const bool phoneBolusStarted = snapshot.activeBolusId != 0U &&
                                           snapshot.activeBolusId != mState.pump.activeBolusId &&
                                           snapshot.activeBolus.source == RequestSource::PHONE;
            // A closed loop gives small boluses all day long: no tone for those
            phoneActed = (phoneBolusStarted && snapshot.activeBolus.activationType != BolusActivationType::COMMANDED) ||
                         snapshot.phoneProfileChanges != mState.pump.phoneProfileChanges;
            mState.hasPumpState = true;
            mState.hasTherapySnapshot = true;
            mState.pump = snapshot;
            mState.reconcilePumpState();
        }
        if (phoneActed)
        {
            playChime(AudioTone::HMI_CONFIRM);
        }
        k_work_submit_to_queue(&mWorkQueue, &mStateUpdateTask.work);
    }) && ok;

    ok = mDispatcher.subscribe<PumpStatus>([this](const PumpStatus &status) {
        {
            utils::lock_guard lock(mStateMutex);
            mState.hasPumpState = true;
            if (status.reservoirAttached.has_value())
            {
                mState.pump.reservoirAttached = *status.reservoirAttached;
            }
            if (status.reservoirLevel.has_value())
            {
                mState.pump.reservoirLevelKnown = true;
                mState.pump.reservoirLevelUnits = status.reservoirLevel->toFloat();
            }
            if (status.primed.has_value())
            {
                mState.pump.primed = *status.primed;
            }
            mState.reconcilePumpState();
        }
        k_work_submit_to_queue(&mWorkQueue, &mStateUpdateTask.work);
    }) && ok;

    ok = mDispatcher.subscribe<BatteryStatus>([this](const BatteryStatus &status) {
        {
            utils::lock_guard lock(mStateMutex);
            mState.hasBatteryState = true;
            mState.battery = status;
        }
        k_work_submit_to_queue(&mWorkQueue, &mStateUpdateTask.work);
    }) && ok;

    ok = mDispatcher.subscribe<PumpAnnunciationStatus>([this](const PumpAnnunciationStatus &status) {
        {
            utils::lock_guard lock(mStateMutex);
            mState.updateAnnunciation(status.annunciation, status.cancel);
        }
        k_work_submit_to_queue(&mWorkQueue, &mStateUpdateTask.work);
    }) && ok;

    // From this screen or from the phone: either way the popup closes.
    ok = mDispatcher.subscribe<AlarmAcknowledge>([this](const AlarmAcknowledge &ack) {
        {
            utils::lock_guard lock(mStateMutex);
            (void)mState.acknowledgeAnnunciation(ack.annunciation);
        }
        k_work_submit_to_queue(&mWorkQueue, &mStateUpdateTask.work);
    }) && ok;

    ok = mDispatcher.subscribe<SafetyRejectionEvent>([this](const SafetyRejectionEvent &rejection) {
        {
            utils::lock_guard lock(mStateMutex);
            mState.lastRejection = rejection;
            ++mState.rejectionSequence;
        }
        k_work_submit_to_queue(&mWorkQueue, &mStateUpdateTask.work);
    }) && ok;

    ok = mDispatcher.subscribe<UpdateModeStatusEvent>([this](const UpdateModeStatusEvent &status) {
        {
            utils::lock_guard lock(mStateMutex);
            mState.updateModeActive = status.active;
            mState.updateModeRejected = status.rejected;
            ++mState.updateModeSequence;
        }
        k_work_submit_to_queue(&mWorkQueue, &mStateUpdateTask.work);
    }) && ok;

    if (!ok)
    {
        LOG_ERR("HmiService failed to subscribe to all events");
    }
}

HmiService::~HmiService()
{
    k_work_queue_drain(&mWorkQueue, true);
}

void HmiService::init()
{
    LOG_DBG("Initializing HmiService");
    k_work_submit_to_queue(&mWorkQueue, &mInitTask.work);
    mDispatcher.dispatch(RequestPumpState{});
    mDispatcher.dispatch(RequestPowerState{});
}

HmiState HmiService::getState() const
{
    utils::lock_guard lock(mStateMutex);
    return mState;
}

void HmiService::flushWork()
{
    struct k_work_sync sync = {};
    (void)k_work_flush(&mInitTask.work, &sync);
    (void)k_work_flush(&mPassKeyDisplayTask.work, &sync);
    (void)k_work_flush(&mBtBluetoothStateChangedTask.work, &sync);
    (void)k_work_flush(&mBtPairingStateTask.work, &sync);
    (void)k_work_flush(&mBolusProgressUpdateTask.work, &sync);
    (void)k_work_flush(&mStateUpdateTask.work, &sync);
}

void HmiService::userBtPairingResponse(struct bt_conn *conn, bool accepted)
{
    mDispatcher.dispatch<BtPassKeyConfirmResponse>({conn, accepted});
}

void HmiService::btPairingModeRequest(bool enable)
{
    mDispatcher.dispatch<BtPairingModeRequest>({enable});
}

void HmiService::bolusRequest(float amount, time_t timestamp)
{
    mDispatcher.dispatch(BolusRequest{amount, timestamp, FROM_SCREEN, BolusActivationType::MANUAL});
}

void HmiService::stopBolusRequest()
{
    mDispatcher.dispatch<StopBolus>({});
}

void HmiService::retractRequest()
{
    mDispatcher.dispatch<RetractRequest>({});
}

void HmiService::primeRequest()
{
    mDispatcher.dispatch<PrimeRequest>({});
}

void HmiService::tempBasalRequest(float rateUph, uint16_t durationMinutes, time_t timestamp)
{
    mDispatcher.dispatch(TempBasalRequest{rateUph, durationMinutes, timestamp, FROM_SCREEN});
}

void HmiService::cancelTempBasalRequest()
{
    mDispatcher.dispatch(CancelTempBasal{FROM_SCREEN});
}

void HmiService::stopTherapyRequest()
{
    mDispatcher.dispatch(StopTherapy{FROM_SCREEN});
}

void HmiService::resumeTherapyRequest()
{
    mDispatcher.dispatch(ResumeTherapy{FROM_SCREEN});
}

void HmiService::basalProfileUpdateRequest(const BasalProfile &profile)
{
    mDispatcher.dispatch(BasalProfileUpdate{profile, FROM_SCREEN});
}

void HmiService::safetyLimitsUpdateRequest(const SafetyLimits &limits)
{
    mDispatcher.dispatch<SafetyLimitsUpdate>({limits});
}

void HmiService::enterUpdateModeRequest()
{
    mDispatcher.dispatch<EnterUpdateModeRequest>({});
}

void HmiService::setDateTimeRequest(time_t unixTimestamp)
{
    mDispatcher.dispatch(SetClock{unixTimestamp});
}

void HmiService::setTimeZoneRequest(const TimeZoneSetting &setting)
{
    mDispatcher.dispatch(SetTimeZone{setting});
}

void HmiService::refusePhoneTimeZoneRequest()
{
    mDispatcher.dispatch(RefusePhoneTimeZone{});
}

void HmiService::setConfirmPhoneTimeZoneRequest(bool confirm)
{
    mDispatcher.dispatch(SetConfirmPhoneTimeZone{confirm});
}

void HmiService::setHmiChimesMuted(bool muted)
{
    {
        utils::lock_guard lock(mStateMutex);
        mState.hmiChimesMuted = muted;
    }
    k_work_submit_to_queue(&mWorkQueue, &mStateUpdateTask.work);
}

void HmiService::setDisplayTimeoutSec(uint16_t timeoutSec)
{
    const uint16_t clamped = std::clamp(timeoutSec, MIN_DISPLAY_TIMEOUT_SEC, MAX_DISPLAY_TIMEOUT_SEC);
    {
        utils::lock_guard lock(mStateMutex);
        mState.displayTimeoutSec = clamped;
    }
    k_work_submit_to_queue(&mWorkQueue, &mStateUpdateTask.work);
}

void HmiService::clockJumpAcknowledgeRequest()
{
    mDispatcher.dispatch<ClockJumpAcknowledge>({});
}

void HmiService::storageFaultResetRequest()
{
    mDispatcher.dispatch<StorageFaultReset>({});
}

void HmiService::clearOcclusionFaultRequest()
{
    mDispatcher.dispatch<ClearOcclusionFault>({});
}

void HmiService::clearHardwareFaultRequest()
{
    mDispatcher.dispatch<ClearHardwareFault>({});
}

void HmiService::acknowledgeAlarm(AnnunciationType type)
{
    mDispatcher.dispatch<AlarmAcknowledge>({type});
}

void HmiService::playChime(AudioTone tone)
{
    bool muted = false;
    {
        utils::lock_guard lock(mStateMutex);
        muted = mState.hmiChimesMuted;
    }
    if (muted)
    {
        return;
    }
    mDispatcher.dispatch<HmiAudioRequest>({tone});
}

IHmiDevice &HmiService::getHmiDevice(IHmiCallback &hmiCallback)
{
#ifdef CONFIG_IB_HMI_VIRTUAL
    static VirtualHmiDevice hmiDevice(hmiCallback);
#elif defined(CONFIG_IB_HMI_INSUBOX)
    static InsuBoxHmiDevice hmiDevice(hmiCallback, mWorkQueue);
#else
#error "No hmi device selected, error in config"
#endif
    return hmiDevice;
}
