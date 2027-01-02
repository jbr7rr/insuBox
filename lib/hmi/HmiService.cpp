#include <algorithm>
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

namespace
{
    constexpr RequestId FROM_SCREEN{RequestSource::PUMP_SCREEN, 0U};

    K_MSGQ_DEFINE(bluetoothStateChangeQueue, sizeof(BtBluetoothStateChanged), CONFIG_BT_MAX_CONN, 4);
    K_MSGQ_DEFINE(pairingStateQueue, sizeof(BtPairingStateChanged), 4, 4);
    constexpr uint16_t MIN_DISPLAY_TIMEOUT_SEC = 15U;
    constexpr uint16_t MAX_DISPLAY_TIMEOUT_SEC = 120U;
}

HmiService::HmiService(EventDispatcher &dispatcher) : HmiService(dispatcher, getHmiDevice(*this, mWorkQueue), true) {}

HmiService::HmiService(EventDispatcher &dispatcher, IHmiDevice &hmiDevice) : HmiService(dispatcher, hmiDevice, false) {}

HmiService::HmiService(EventDispatcher &dispatcher, IHmiDevice &hmiDevice, bool essentialQueue)
    : mDispatcher(dispatcher), mHmiDevice(hmiDevice), mQueueEssential(essentialQueue)
{
    LOG_DBG("HmiService constructor");
#ifdef CONFIG_IB_HMI_DISPLAY_TIMEOUT_SEC
    mState.displayTimeoutSec = std::clamp(static_cast<uint16_t>(CONFIG_IB_HMI_DISPLAY_TIMEOUT_SEC),
                                          MIN_DISPLAY_TIMEOUT_SEC, MAX_DISPLAY_TIMEOUT_SEC);
#endif
    mState.updateModeSupported = IS_ENABLED(CONFIG_IB_DFU);

    k_work_queue_init(&mWorkQueue);
    const k_work_queue_config config = {.name = "hmi", .no_yield = false, .essential = mQueueEssential};
    k_work_queue_start(&mWorkQueue, mWorkQueueBuffer, K_THREAD_STACK_SIZEOF(mWorkQueueBuffer), 0, &config);

    mInitTask.service = this;
    k_work_init(&mInitTask.work, [](struct k_work *work) {
        auto *container = CONTAINER_OF(work, SimpleTask, work);
        container->service->mHmiDevice.init();
    });

    mPassKeyDisplayTask.service = this;
    k_work_init(&mPassKeyDisplayTask.work, [](struct k_work *work) {
        auto *container = CONTAINER_OF(work, SimpleTask, work);
        struct bt_conn *conn = nullptr;
        unsigned int passkey = 0U;
        bool hasPending = false;
        {
            utils::lock_guard lock(container->service->mStateMutex);
            hasPending = container->service->mPassKeyPending;
            conn = container->service->mPendingPassKeyConn;
            passkey = container->service->mPendingPassKey;
            container->service->mPassKeyPending = false;
        }
        if (hasPending)
        {
            container->service->mHmiDevice.onUserBtPairingRequest(conn, passkey);
        }
    });

    mStateUpdateTask.service = this;
    k_work_init(&mStateUpdateTask.work, [](struct k_work *work) {
        auto *container = CONTAINER_OF(work, SimpleTask, work);
        const HmiState snapshot = container->service->getState();
        container->service->mHmiDevice.onStateUpdated(snapshot);
    });

    mBasalTemplateViewTask.service = this;
    k_work_init(&mBasalTemplateViewTask.work, [](struct k_work *work) {
        auto *container = CONTAINER_OF(work, SimpleTask, work);
        BasalTemplateView view{};
        bool hasView = false;
        {
            utils::lock_guard lock(container->service->mStateMutex);
            hasView = container->service->mHasPendingTemplateView;
            if (hasView)
            {
                view = container->service->mPendingTemplateView;
                container->service->mHasPendingTemplateView = false;
            }
        }
        if (hasView)
        {
            container->service->mHmiDevice.onBasalTemplateView(view);
        }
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
            k_work_submit_to_queue(&container->service->mWorkQueue, work);
            return;
        }

        container->service->mHmiDevice.onBtBluetoothStateChanged(state.conn, state.state);
        if (k_msgq_num_used_get(&bluetoothStateChangeQueue) > 0)
        {
            k_work_submit_to_queue(&container->service->mWorkQueue, work);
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
    const bool btOk = subscribeBluetoothEvents();
    const bool pumpOk = subscribePumpAndSystemEvents();
    if (!btOk || !pumpOk)
    {
        LOG_ERR("HmiService failed to subscribe to all events");
    }
}

bool HmiService::subscribeBluetoothEvents()
{
    bool ok = true;

    ok = mDispatcher.subscribe<BtPassKeyConfirmRequest>([this](const BtPassKeyConfirmRequest &request) {
        {
            utils::lock_guard lock(mStateMutex);
            if (mPassKeyPending)
            {
                LOG_ERR("Passkey display task is busy");
                mDispatcher.dispatch<BtPassKeyConfirmResponse>({request.conn, false});
                return;
            }
            mPassKeyPending = true;
            mPendingPassKeyConn = request.conn;
            mPendingPassKey = request.passkey;
        }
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
        if (pairing.state == BtPairingState::SUCCEEDED)
        {
            playChime(AudioTone::HMI_SUCCESS);
        }
        if (k_msgq_put(&pairingStateQueue, &pairing, K_NO_WAIT) != 0)
        {
            LOG_ERR("Pairing state queue is full, dropping update");
        }
        k_work_submit_to_queue(&mWorkQueue, &mBtPairingStateTask.work);
    }) && ok;

    ok = mDispatcher.subscribe<BtFlightModeStateChanged>([this](const BtFlightModeStateChanged &flightMode) {
        {
            utils::lock_guard lock(mStateMutex);
            mState.flightMode = flightMode.enabled;
            if (flightMode.enabled && flightMode.fromPhone)
            {
                ++mState.phoneFlightModeSequence;
            }
        }
        k_work_submit_to_queue(&mWorkQueue, &mStateUpdateTask.work);
    }) && ok;

    return ok;
}

bool HmiService::subscribePumpAndSystemEvents()
{
    bool ok = true;

    ok = mDispatcher.subscribe<BolusProgressUpdate>([this](const BolusProgressUpdate &update) {
        if (update.kind != DeliveryKind::BOLUS)
        {
            return;
        }
        bool completedFull = false;
        {
            utils::lock_guard lock(mStateMutex);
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
                else if (update.requestedAmount > 0.0f)
                {
                    completedFull = true;
                }
            }
        }
        if (completedFull)
        {
            playChime(AudioTone::HMI_SUCCESS);
        }
        k_work_submit_to_queue(&mWorkQueue, &mStateUpdateTask.work);
    }) && ok;

    ok = mDispatcher.subscribe<PumpTherapySnapshot>([this](const PumpTherapySnapshot &snapshot) {
        bool phoneActed = false;
        {
            utils::lock_guard lock(mStateMutex);
            if (snapshot.snapshotSequence != 0U && snapshot.snapshotSequence < mLastSnapshotSequence)
            {
                return;
            }
            if (snapshot.snapshotSequence != 0U)
            {
                mLastSnapshotSequence = snapshot.snapshotSequence;
            }
            const bool phoneBolusStarted = snapshot.activeBolusId != 0U &&
                                           snapshot.activeBolusId != mState.pump.activeBolusId &&
                                           snapshot.activeBolus.source == RequestSource::PHONE;
            // A closed loop gives small boluses all day long: no tone for those
            phoneActed = (phoneBolusStarted && snapshot.activeBolus.activationType != BolusActivationType::COMMANDED) ||
                         snapshot.phoneProfileChanges != mState.pump.phoneProfileChanges;
            mState.hasPumpState = true;
            mState.pump = snapshot;
        }
        if (phoneActed)
        {
            playChime(AudioTone::HMI_CONFIRM);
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

    ok = mDispatcher.subscribe<SafetyRejectionEvent>([this](const SafetyRejectionEvent &rejection) {
        {
            utils::lock_guard lock(mStateMutex);
            mState.lastRejection = rejection;
            ++mState.rejectionSequence;
        }
        k_work_submit_to_queue(&mWorkQueue, &mStateUpdateTask.work);
    }) && ok;

    ok = mDispatcher.subscribe<CalibrationProgressUpdate>([this](const CalibrationProgressUpdate &update) {
        {
            utils::lock_guard lock(mStateMutex);
            mState.hasCalibrationProgress = !update.completed;
            mState.calibrationProgress = update;
            if (update.completed && update.outcome != CalibrationOutcome::NONE)
            {
                mState.lastCalibrationOutcome = update.outcome;
                ++mState.calibrationOutcomeSequence;
            }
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

    ok = mDispatcher.subscribe<BasalTemplateView>([this](const BasalTemplateView &view) {
        if (view.request.source != RequestSource::PUMP_SCREEN)
        {
            return;
        }
        {
            utils::lock_guard lock(mStateMutex);
            if (view.request.number != mTemplateReadRequestNumber)
            {
                return;
            }
            mPendingTemplateView = view;
            mHasPendingTemplateView = true;
        }
        k_work_submit_to_queue(&mWorkQueue, &mBasalTemplateViewTask.work);
    }) && ok;

    return ok;
}

HmiService::~HmiService()
{
    (void)k_work_queue_drain(&mWorkQueue, true);
    if (!mQueueEssential)
    {
        const int err = k_work_queue_stop(&mWorkQueue, K_FOREVER);
        if (err != 0)
        {
            LOG_ERR("Failed to stop HMI work queue: %d", err);
        }
    }
}

void HmiService::init()
{
    LOG_DBG("Initializing HmiService");
    k_work_submit_to_queue(&mWorkQueue, &mInitTask.work);
    mDispatcher.dispatch(RequestPumpState{});
    mDispatcher.dispatch(RequestPowerState{});
    mDispatcher.dispatch(BtFlightModeStatusRequest{});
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
    (void)k_work_flush(&mStateUpdateTask.work, &sync);
    (void)k_work_flush(&mBasalTemplateViewTask.work, &sync);
}

void HmiService::userBtPairingResponse(struct bt_conn *conn, bool accepted)
{
    mDispatcher.dispatch<BtPassKeyConfirmResponse>({conn, accepted});
}

void HmiService::btPairingModeRequest(bool enable)
{
    mDispatcher.dispatch<BtPairingModeRequest>({enable});
}

void HmiService::setFlightModeRequest(bool enable)
{
    mDispatcher.dispatch<BtFlightModeRequest>({enable, false});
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

void HmiService::calibrateRequest()
{
    mDispatcher.dispatch<CalibrateRequest>({});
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

void HmiService::basalProfileUpdateRequest(const BasalProfile &profile, uint8_t templateNumber,
                                           uint32_t expectedRevision)
{
    mDispatcher.dispatch(BasalProfileUpdate{profile, FROM_SCREEN, templateNumber, expectedRevision});
}

void HmiService::basalTemplateReadRequest(uint8_t templateNumber)
{
    uint16_t requestNumber = 0U;
    {
        utils::lock_guard lock(mStateMutex);
        requestNumber = ++mTemplateReadRequestNumber;
    }
    mDispatcher.dispatch(BasalTemplateRead{templateNumber, RequestId{RequestSource::PUMP_SCREEN, requestNumber}});
}

void HmiService::basalTemplateActivateRequest(uint8_t templateNumber, uint32_t expectedRevision)
{
    mDispatcher.dispatch(BasalTemplateActivate{templateNumber, FROM_SCREEN, expectedRevision});
}

void HmiService::basalTemplateResetRequest(uint8_t templateNumber, uint32_t expectedRevision)
{
    if (!BasalProfileTemplates::isValidTemplateNumber(templateNumber))
    {
        return;
    }
    mDispatcher.dispatch(
        BasalTemplateReset{BasalProfileTemplates::maskFor(templateNumber), FROM_SCREEN, expectedRevision});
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

void HmiService::clearMagneticFaultRequest()
{
    mDispatcher.dispatch<ClearMagneticFault>({});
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

IHmiDevice &HmiService::getHmiDevice(IHmiCallback &hmiCallback, k_work_q &workQueue)
{
#ifdef CONFIG_IB_HMI_VIRTUAL
    ARG_UNUSED(workQueue);
    static VirtualHmiDevice hmiDevice(hmiCallback);
#elif defined(CONFIG_IB_HMI_INSUBOX)
    static InsuBoxHmiDevice hmiDevice(hmiCallback, workQueue);
#else
#error "No hmi device selected, error in config"
#endif
    return hmiDevice;
}
