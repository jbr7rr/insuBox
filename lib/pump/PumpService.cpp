#include <pump/NvsStorage.h>
#include <pump/PumpService.h>
#include <pump/VirtualPumpDevice.h>
#include <pump/insubox/InsuBoxDevice.h>

#include <algorithm>
#include <atomic>
#include <cmath>

#define LOG_LEVEL LOG_LEVEL_DBG
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_pump_service);

namespace
{
    constexpr size_t PUMP_SERVICE_WORKQ_STACK_SIZE = 4096U;
    constexpr int PUMP_SERVICE_WORKQ_PRIORITY = 5;

    K_THREAD_STACK_DEFINE(sPumpServiceWorkqStack, PUMP_SERVICE_WORKQ_STACK_SIZE);

    class MutexGuard
    {
    public:
        explicit MutexGuard(struct k_mutex &mutex) : mMutex(mutex)
        {
            (void)k_mutex_lock(&mMutex, K_FOREVER);
        }
        ~MutexGuard()
        {
            (void)k_mutex_unlock(&mMutex);
        }

        MutexGuard(const MutexGuard &) = delete;
        MutexGuard &operator=(const MutexGuard &) = delete;

    private:
        struct k_mutex &mMutex;
    };
} // namespace

PumpService::PumpService(EventDispatcher &dispatcher)
    : PumpService(dispatcher, getPumpDevice(*this), getDefaultStorage(), getDefaultClock(), getDefaultWorkQueue())
{
}

PumpService::PumpService(EventDispatcher &dispatcher, IPumpDevice &pumpDevice)
    : PumpService(dispatcher, pumpDevice, getDefaultStorage(), getDefaultClock(), getDefaultWorkQueue())
{
}

PumpService::PumpService(EventDispatcher &dispatcher, IPumpDevice &pumpDevice, IStorage &storage, IClock &clock)
    : PumpService(dispatcher, pumpDevice, storage, clock, getDefaultWorkQueue())
{
}

PumpService::PumpService(EventDispatcher &dispatcher, IPumpDevice &pumpDevice, IStorage &storage, IClock &clock,
                         struct k_work_q &workQueue)
    : mDispatcher(dispatcher), mPumpDevice(pumpDevice), mClock(clock), mWorkQueue(workQueue), mLedger(storage),
      mSafetySupervisor(mClock, mLedger)
{
    LOG_DBG("PumpService constructor");
    (void)k_mutex_init(&mMutex);
    k_msgq_init(&mCommandQueue, reinterpret_cast<char *>(mCommandQueueBuf), sizeof(ServiceCommand),
                COMMAND_QUEUE_DEPTH);

    mCommandWork.service = this;
    k_work_init(&mCommandWork.work, [](struct k_work *work) {
        auto *container = CONTAINER_OF(work, CommandWorkContainer, work);
        container->service->processQueuedCommands();
    });

    mUsbWork.service = this;
    k_work_init(&mUsbWork.work, [](struct k_work *work) {
        auto *container = CONTAINER_OF(work, CommandWorkContainer, work);
        container->service->handleUsbStateSync();
    });

    mBasalWork.service = this;
    k_work_init_delayable(&mBasalWork.work, [](struct k_work *work) {
        auto *dwork = k_work_delayable_from_work(work);
        auto *container = CONTAINER_OF(dwork, BasalWorkContainer, work);
        container->service->tickBasal();
        (void)k_work_reschedule_for_queue(&container->service->mWorkQueue, &container->work,
                                          K_SECONDS(BASAL_TICK_INTERVAL_SEC));
    });

    subscribeEvents();
}

PumpService::~PumpService()
{
    struct k_work_sync sync = {};
    (void)k_work_cancel_delayable_sync(&mBasalWork.work, &sync);
    (void)k_work_cancel_sync(&mUsbWork.work, &sync);
    (void)k_work_cancel_sync(&mCommandWork.work, &sync);
    k_msgq_purge(&mCommandQueue);
}

void PumpService::flushCommands()
{
    struct k_work_sync sync = {};
    (void)k_work_flush(&mUsbWork.work, &sync);
    (void)k_work_flush(&mCommandWork.work, &sync);
}

void PumpService::enqueueCommand(const ServiceCommand &cmd)
{
    ServiceCommand stamped = cmd;
    stamped.stopGeneration = mStopGeneration.load(std::memory_order_acquire);
    const int rc = k_msgq_put(&mCommandQueue, &stamped, K_NO_WAIT);
    if (rc != 0)
    {
        LOG_ERR("PumpService command queue full (cmd=%u, rc=%d)", static_cast<unsigned>(cmd.type), rc);
        float requestedUnits = 0.0f;
        if (cmd.type == CommandType::BOLUS_REQUEST)
        {
            requestedUnits = cmd.payload.bolus.amount;
        }
        else if (cmd.type == CommandType::TEMP_BASAL_REQUEST)
        {
            requestedUnits = cmd.payload.tempBasal.rateUph;
        }
        mDispatcher.dispatch(SafetyRejectionEvent{SafetyRejectReason::PUMP_BUSY, requestedUnits});
        return;
    }

    const int submitRc = k_work_submit_to_queue(&mWorkQueue, &mCommandWork.work);
    if (submitRc < 0)
    {
        LOG_ERR("Failed to submit PumpService command work: %d", submitRc);
    }
}

void PumpService::processQueuedCommands()
{
    ServiceCommand cmd{};
    for (size_t i = 0U; i < COMMAND_QUEUE_DEPTH; ++i)
    {
        if (k_msgq_get(&mCommandQueue, &cmd, K_NO_WAIT) != 0)
        {
            break;
        }
        dispatchCommand(cmd);
    }

    if (k_msgq_num_used_get(&mCommandQueue) > 0U)
    {
        (void)k_work_submit_to_queue(&mWorkQueue, &mCommandWork.work);
    }
}

void PumpService::dispatchCommand(const ServiceCommand &cmd)
{
    switch (cmd.type)
    {
    case CommandType::BOLUS_REQUEST:
        handleBolusRequest(cmd.payload.bolus, cmd.stopGeneration);
        break;
    case CommandType::RETRACT_REQUEST:
        handleRetractRequest();
        break;
    case CommandType::PRIME_REQUEST:
        handlePrimeRequest(cmd.stopGeneration);
        break;
    case CommandType::TEMP_BASAL_REQUEST:
        handleTempBasalRequest(cmd.payload.tempBasal);
        break;
    case CommandType::CANCEL_TEMP_BASAL:
        handleCancelTempBasal();
        break;
    case CommandType::BASAL_PROFILE_UPDATE:
        handleBasalProfileUpdate(cmd.payload.basalProfile);
        break;
    case CommandType::SAFETY_LIMITS_UPDATE:
        handleSafetyLimitsUpdate(cmd.payload.safetyLimits);
        break;
    case CommandType::CLOCK_JUMP_ACK:
        handleClockJumpAcknowledge();
        break;
    case CommandType::STORAGE_FAULT_RESET:
        handleStorageFaultReset();
        break;
    default:
        LOG_ERR("Unknown PumpService command type: %u", static_cast<unsigned>(cmd.type));
        break;
    }
}

void PumpService::subscribeEvents()
{
    const bool subBolus = mDispatcher.subscribe<BolusRequest>([this](const BolusRequest &request) {
        ServiceCommand cmd{};
        cmd.type = CommandType::BOLUS_REQUEST;
        cmd.payload.bolus = request;
        enqueueCommand(cmd);
    });
    const bool subStop = mDispatcher.subscribe<StopBolus>([this](const StopBolus &stop) {
        (void)stop;
        handleStopBolus();
    });
    const bool subRetract = mDispatcher.subscribe<RetractRequest>([this](const RetractRequest &retract) {
        (void)retract;
        ServiceCommand cmd{};
        cmd.type = CommandType::RETRACT_REQUEST;
        enqueueCommand(cmd);
    });
    const bool subPrime = mDispatcher.subscribe<PrimeRequest>([this](const PrimeRequest &prime) {
        (void)prime;
        ServiceCommand cmd{};
        cmd.type = CommandType::PRIME_REQUEST;
        enqueueCommand(cmd);
    });
    const bool subTbr = mDispatcher.subscribe<TempBasalRequest>([this](const TempBasalRequest &request) {
        ServiceCommand cmd{};
        cmd.type = CommandType::TEMP_BASAL_REQUEST;
        cmd.payload.tempBasal = request;
        enqueueCommand(cmd);
    });
    const bool subCancelTbr = mDispatcher.subscribe<CancelTempBasal>([this](const CancelTempBasal &cancel) {
        (void)cancel;
        ServiceCommand cmd{};
        cmd.type = CommandType::CANCEL_TEMP_BASAL;
        enqueueCommand(cmd);
    });
    const bool subBasalProfile = mDispatcher.subscribe<BasalProfileUpdate>([this](const BasalProfileUpdate &update) {
        ServiceCommand cmd{};
        cmd.type = CommandType::BASAL_PROFILE_UPDATE;
        cmd.payload.basalProfile = update;
        enqueueCommand(cmd);
    });
    const bool subLimits = mDispatcher.subscribe<SafetyLimitsUpdate>([this](const SafetyLimitsUpdate &update) {
        ServiceCommand cmd{};
        cmd.type = CommandType::SAFETY_LIMITS_UPDATE;
        cmd.payload.safetyLimits = update;
        enqueueCommand(cmd);
    });
    const bool subUsb =
        mDispatcher.subscribe<UsbConnectionStateChanged>([this](const UsbConnectionStateChanged &event) {
            // Update atomic flag immediately so a full command queue can never drop the wear-interlock
            mUsbConnected.store(event.connected, std::memory_order_release);
            if (event.connected)
            {
                mStopGeneration.fetch_add(1U, std::memory_order_acq_rel);
            }
            const int submitRc = k_work_submit_to_queue(&mWorkQueue, &mUsbWork.work);
            if (submitRc < 0)
            {
                LOG_ERR("Failed to submit USB state sync work: %d", submitRc);
            }
        });
    const bool subClockAck = mDispatcher.subscribe<ClockJumpAcknowledge>([this](const ClockJumpAcknowledge &ack) {
        (void)ack;
        ServiceCommand cmd{};
        cmd.type = CommandType::CLOCK_JUMP_ACK;
        enqueueCommand(cmd);
    });
    const bool subFaultReset = mDispatcher.subscribe<StorageFaultReset>([this](const StorageFaultReset &reset) {
        (void)reset;
        ServiceCommand cmd{};
        cmd.type = CommandType::STORAGE_FAULT_RESET;
        enqueueCommand(cmd);
    });

    if (!subBolus || !subStop || !subRetract || !subPrime || !subTbr || !subCancelTbr || !subBasalProfile ||
        !subLimits || !subUsb || !subClockAck || !subFaultReset)
    {
        LOG_ERR("PumpService failed to subscribe to all pump events");
    }
}

void PumpService::init()
{
    LOG_DBG("Initializing PumpService");
    bool initFailed = false;
    bool basalClamped = false;
    {
        MutexGuard lock(mMutex);
        const int ledgerRc = mLedger.init();
        if (ledgerRc != 0)
        {
            LOG_ERR("DeliveryLedger init failed (%d); latching fault lockout", ledgerRc);
            mSafetySupervisor.setFaultLockout(true);
            initFailed = true;
        }
        basalClamped = mLedger.wasBasalProfileClampedOnInit();
        if (basalClamped)
        {
            (void)mLedger.appendLog(LedgerEventType::ALARM, 0.0f, static_cast<uint16_t>(AnnunciationType::MAX_DELIVERY),
                                    mClock.now());
        }

        (void)mSafetySupervisor.setLimits(mLedger.getSafetyLimits());
        mSafetySupervisor.seedMinValidTimestamp(mLedger.getNewestDeliveryTimestamp());
        (void)mBasalScheduler.setProfile(mLedger.getBasalProfile(), mSafetySupervisor.getLimits().maxBasalRateUph);
        mBasalScheduler.resetAnchor();

        const PlungerState &plunger = mLedger.getPlungerState();
        mSafetySupervisor.setReservoirState(plunger.reservoirAttached, plunger.reservoirKnown, plunger.reservoirUnits);
        mSafetySupervisor.setPrimed(plunger.primed);
    }

    if (initFailed)
    {
        mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::SYSTEM_ISSUE, false});
    }
    if (basalClamped)
    {
        mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::MAX_DELIVERY, false});
    }

    mPumpDevice.init();
    (void)k_work_reschedule_for_queue(&mWorkQueue, &mBasalWork.work, K_SECONDS(BASAL_TICK_INTERVAL_SEC));
}

PumpService::ClockSyncSideEffects PumpService::syncPumpClockLocked(time_t now)
{
    ClockSyncSideEffects effects{};
    if (now <= 0)
    {
        return effects;
    }

    const ClockSyncResult sync = mSafetySupervisor.syncClock(now);
    if (sync.shiftDeltaSec != 0)
    {
        (void)mLedger.shiftDeliveryTimestamps(sync.shiftDeltaSec, now);
        // Re-anchor basal accrual on any detected wall-clock correction (even below the latch threshold)
        // so forward time corrections never integrate jumped wall-clock time as extra basal.
        mBasalScheduler.resetAnchor();
    }
    if (sync.jumpLatched)
    {
        effects.jumpLatched = true;
        if (mBasalScheduler.isTbrActive())
        {
            mBasalScheduler.cancelTbr();
            effects.tbrCanceled = true;
        }
        mBasalScheduler.resetAnchor();
        (void)mLedger.appendLog(LedgerEventType::ALARM, 0.0f, static_cast<uint16_t>(AnnunciationType::DATE_TIME_ISSUE),
                                now);
    }
    return effects;
}

void PumpService::emitRejection(const SafetyDecision &decision, float requestedUnits)
{
    mDispatcher.dispatch(SafetyRejectionEvent{decision.reason, requestedUnits});
    if (decision.annunciation.has_value())
    {
        mDispatcher.dispatch(PumpAnnunciationStatus{*decision.annunciation, false});
    }
}

void PumpService::handleBolusRequest(const BolusRequest &request, uint32_t stopGeneration)
{
    LOG_DBG("Bolus request received: %.2f", static_cast<double>(request.amount));
    SafetyDecision decision{};
    ClockSyncSideEffects clockSync{};
    bool shouldDeliver = false;
    bool canceledBeforeStart = false;
    {
        MutexGuard lock(mMutex);
        mSafetySupervisor.setUsbConnected(mUsbConnected.load(std::memory_order_acquire));
        if (mStopGeneration.load(std::memory_order_acquire) != stopGeneration)
        {
            canceledBeforeStart = true;
        }
        else
        {
            const time_t now = mClock.now();
            clockSync = syncPumpClockLocked(now);
            decision = mSafetySupervisor.evaluateBolus(request.amount, request.timestamp);
            if (decision.allowed)
            {
                const float startReservoir = mSafetySupervisor.getReservoirLevelUnits();
                const int ledgerRc = mLedger.beginDelivery(DeliveryKind::BOLUS, request.amount, startReservoir, now);
                if (ledgerRc != 0)
                {
                    LOG_ERR("Failed to persist in-flight bolus (%d); blocking actuation", ledgerRc);
                    decision = SafetyDecision{false, SafetyRejectReason::STORAGE_ERROR, AnnunciationType::SYSTEM_ISSUE};
                }
                else if (mStopGeneration.load(std::memory_order_acquire) != stopGeneration)
                {
                    (void)mLedger.commitDelivery(0.0f, startReservoir, true, now);
                    canceledBeforeStart = true;
                }
                else
                {
                    mSafetySupervisor.setActiveMode(PumpActiveMode::DELIVERING_BOLUS);
                    shouldDeliver = true;
                }
            }
            else if (decision.annunciation.has_value() && decision.reason != SafetyRejectReason::STORAGE_ERROR &&
                     decision.reason != SafetyRejectReason::CLOCK_JUMP)
            {
                (void)mLedger.appendLog(LedgerEventType::ALARM, request.amount,
                                        static_cast<uint16_t>(*decision.annunciation), (now > 0) ? now : 0);
            }
        }
    }

    if (clockSync.tbrCanceled)
    {
        mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::TBR_OVER, false});
    }

    if (canceledBeforeStart)
    {
        LOG_INF("Dropping queued bolus superseded by StopBolus");
        mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::BOLUS_CANCELED, false});
        return;
    }

    if (!shouldDeliver)
    {
        LOG_WRN("Bolus rejected by SafetySupervisor (reason=%u)", static_cast<unsigned>(decision.reason));
        emitRejection(decision, request.amount);
        return;
    }

    mPumpDevice.onBolusRequest(request.amount, request.timestamp);
    if (mStopGeneration.load(std::memory_order_acquire) != stopGeneration)
    {
        mPumpDevice.onStopBolusRequest();
    }
}

void PumpService::handleStopBolus()
{
    LOG_DBG("Stop bolus request received");
    mStopGeneration.fetch_add(1U, std::memory_order_acq_rel);
    // Immediate, lock-free emergency stop: never queued or blocked behind flash writes
    if (mSafetySupervisor.evaluateStop().allowed)
    {
        mPumpDevice.onStopBolusRequest();
    }
}

void PumpService::handleRetractRequest()
{
    LOG_DBG("Retract request received");
    SafetyDecision decision{};
    {
        MutexGuard lock(mMutex);
        decision = mSafetySupervisor.evaluateRetract();
        if (decision.allowed)
        {
            mSafetySupervisor.setActiveMode(PumpActiveMode::RETRACTING);
            mSafetySupervisor.setPrimed(false);
            syncPlungerStateToLedger();
            (void)mLedger.appendLog(LedgerEventType::RETRACT, 0.0f, 0U, mClock.now());
        }
    }

    if (!decision.allowed)
    {
        emitRejection(decision, 0.0f);
        return;
    }

    mPumpDevice.onRetractRequest();
}

void PumpService::handlePrimeRequest(uint32_t stopGeneration)
{
    LOG_DBG("Prime request received");
    SafetyDecision decision{};
    bool canceledBeforeStart = false;
    {
        MutexGuard lock(mMutex);
        mSafetySupervisor.setUsbConnected(mUsbConnected.load(std::memory_order_acquire));
        if (mStopGeneration.load(std::memory_order_acquire) != stopGeneration)
        {
            canceledBeforeStart = true;
        }
        else
        {
            decision = mSafetySupervisor.evaluatePrime();
            if (decision.allowed)
            {
                mSafetySupervisor.setActiveMode(PumpActiveMode::PRIMING);
            }
        }
    }

    if (canceledBeforeStart)
    {
        LOG_INF("Dropping queued prime superseded by StopBolus");
        return;
    }

    if (!decision.allowed)
    {
        emitRejection(decision, 0.0f);
        return;
    }

    mPumpDevice.onPrimeRequest();
    if (mStopGeneration.load(std::memory_order_acquire) != stopGeneration)
    {
        mPumpDevice.onStopBolusRequest();
    }
}

void PumpService::handleTempBasalRequest(const TempBasalRequest &request)
{
    SafetyDecision decision{};
    ClockSyncSideEffects clockSync{};
    {
        MutexGuard lock(mMutex);
        mSafetySupervisor.setUsbConnected(mUsbConnected.load(std::memory_order_acquire));
        const time_t now = mClock.now();
        clockSync = syncPumpClockLocked(now);
        decision = mSafetySupervisor.evaluateTempBasal(request.rateUph, request.durationMinutes, now);
        if (decision.allowed)
        {
            const float maxRate = mSafetySupervisor.getLimits().maxBasalRateUph;
            if (!mBasalScheduler.startTbr(request.rateUph, request.durationMinutes, now, maxRate))
            {
                decision = SafetyDecision{false, SafetyRejectReason::INVALID_INPUT, std::nullopt};
            }
        }
        else if (decision.annunciation.has_value() && decision.reason != SafetyRejectReason::STORAGE_ERROR &&
                 decision.reason != SafetyRejectReason::CLOCK_JUMP)
        {
            (void)mLedger.appendLog(LedgerEventType::ALARM, request.rateUph,
                                    static_cast<uint16_t>(*decision.annunciation), (now > 0) ? now : 0);
        }
    }

    if (clockSync.tbrCanceled)
    {
        mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::TBR_OVER, false});
    }
    if (!decision.allowed)
    {
        emitRejection(decision, request.rateUph);
    }
}

void PumpService::handleCancelTempBasal()
{
    {
        MutexGuard lock(mMutex);
        mBasalScheduler.cancelTbr();
    }
    mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::TBR_CANCELED, false});
}

void PumpService::handleBasalProfileUpdate(const BasalProfileUpdate &update)
{
    SafetyDecision decision{};
    {
        MutexGuard lock(mMutex);
        decision = mSafetySupervisor.evaluateBasalProfile(update.profile);
        if (decision.allowed)
        {
            const int rc = mLedger.saveBasalProfile(update.profile);
            if (rc != 0)
            {
                decision = SafetyDecision{false, SafetyRejectReason::STORAGE_ERROR, AnnunciationType::SYSTEM_ISSUE};
            }
            else
            {
                (void)mBasalScheduler.setProfile(update.profile, mSafetySupervisor.getLimits().maxBasalRateUph);
            }
        }
    }

    if (!decision.allowed)
    {
        emitRejection(decision, 0.0f);
    }
}

void PumpService::handleSafetyLimitsUpdate(const SafetyLimitsUpdate &update)
{
    SafetyDecision decision{true, SafetyRejectReason::NONE, std::nullopt};
    bool clampedActiveBasal = false;
    {
        MutexGuard lock(mMutex);
        if (!update.limits.isValid())
        {
            decision = SafetyDecision{false, SafetyRejectReason::INVALID_INPUT, std::nullopt};
        }
        else
        {
            const int rc = mLedger.saveSafetyLimits(update.limits);
            if (rc != 0)
            {
                decision = SafetyDecision{false, SafetyRejectReason::STORAGE_ERROR, AnnunciationType::SYSTEM_ISSUE};
            }
            else
            {
                (void)mSafetySupervisor.setLimits(update.limits);
                clampedActiveBasal = mBasalScheduler.enforceMaxBasalRate(update.limits.maxBasalRateUph);
                if (clampedActiveBasal)
                {
                    (void)mLedger.saveBasalProfile(mBasalScheduler.getProfile());
                }
            }
        }
    }

    if (!decision.allowed)
    {
        emitRejection(decision, 0.0f);
    }
    else if (clampedActiveBasal)
    {
        mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::MAX_DELIVERY, false});
    }
}

void PumpService::handleUsbStateSync()
{
    const bool connected = mUsbConnected.load(std::memory_order_acquire);
    bool shouldAbortActive = false;
    {
        MutexGuard lock(mMutex);
        const bool wasConnected = mSafetySupervisor.isUsbConnected();
        mSafetySupervisor.setUsbConnected(connected);
        if (connected)
        {
            if (!wasConnected)
            {
                const time_t now = mClock.now();
                (void)mLedger.appendLog(LedgerEventType::ALARM, 0.0f,
                                        static_cast<uint16_t>(AnnunciationType::SYSTEM_ISSUE), (now > 0) ? now : 0);
            }
            const PumpActiveMode mode = mSafetySupervisor.getActiveMode();
            shouldAbortActive = (mode == PumpActiveMode::DELIVERING_BOLUS || mode == PumpActiveMode::DELIVERING_BASAL ||
                                 mode == PumpActiveMode::PRIMING);
        }
        else
        {
            mBasalScheduler.resetAnchor();
        }
    }

    if (connected)
    {
        LOG_WRN("USB-C connected: wear interlock engaged");
        if (shouldAbortActive)
        {
            mPumpDevice.onStopBolusRequest();
            mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::SYSTEM_ISSUE, false});
        }
    }
}

void PumpService::handleClockJumpAcknowledge()
{
    ClockSyncSideEffects clockSync{};
    {
        MutexGuard lock(mMutex);
        const time_t now = mClock.now();
        if (now <= 0)
        {
            return;
        }

        if (mSafetySupervisor.hasSeenClock())
        {
            // Shift any drift since last observation (does not double-shift already-shifted records)
            clockSync = syncPumpClockLocked(now);
        }
        else
        {
            // Post-reboot backward clock correction: clamp future-dated records down to now
            (void)mLedger.clampFutureDeliveryTimestamps(now);
        }

        if (mSafetySupervisor.acknowledgeClockJump(now))
        {
            mBasalScheduler.resetAnchor();
        }
    }

    if (clockSync.tbrCanceled)
    {
        mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::TBR_OVER, false});
    }
}

void PumpService::handleStorageFaultReset()
{
    SafetyDecision decision{true, SafetyRejectReason::NONE, std::nullopt};
    bool clearedLockout = false;
    {
        MutexGuard lock(mMutex);
        if (!mSafetySupervisor.isFaulted())
        {
            return;
        }
        const int rc = mLedger.resetCorruptedState(mClock.now());
        if (rc != 0)
        {
            LOG_ERR("StorageFaultReset failed (%d); remaining in fault lockout", rc);
            decision = SafetyDecision{false, SafetyRejectReason::STORAGE_ERROR, AnnunciationType::SYSTEM_ISSUE};
        }
        else
        {
            mSafetySupervisor.setFaultLockout(false);
            (void)mSafetySupervisor.setLimits(mLedger.getSafetyLimits());
            mSafetySupervisor.seedMinValidTimestamp(mLedger.getNewestDeliveryTimestamp());
            (void)mBasalScheduler.setProfile(mLedger.getBasalProfile(), mSafetySupervisor.getLimits().maxBasalRateUph);
            mBasalScheduler.resetAnchor();
            const PlungerState &plunger = mLedger.getPlungerState();
            mSafetySupervisor.setReservoirState(plunger.reservoirAttached, plunger.reservoirKnown,
                                                plunger.reservoirUnits);
            mSafetySupervisor.setPrimed(plunger.primed);
            clearedLockout = true;
            LOG_WRN("StorageFaultReset succeeded: lockout cleared (corrupted keys reset, pump unprimed)");
        }
    }

    if (!decision.allowed)
    {
        emitRejection(decision, 0.0f);
    }
    else if (clearedLockout)
    {
        mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::SYSTEM_ISSUE, true});
    }
}

void PumpService::tickBasal()
{
    const uint32_t stopGeneration = mStopGeneration.load(std::memory_order_acquire);
    BasalTickResult tickResult{};
    ClockSyncSideEffects clockSync{};
    SafetyDecision decision{true, SafetyRejectReason::NONE, std::nullopt};
    bool shouldDeliver = false;
    time_t now = 0;

    {
        MutexGuard lock(mMutex);
        mSafetySupervisor.setUsbConnected(mUsbConnected.load(std::memory_order_acquire));
        now = mClock.now();
        const int64_t nowUptime = mClock.uptimeSeconds();
        clockSync = syncPumpClockLocked(now);
        const int64_t maxElapsedSec = (mBasalScheduler.isAnchored() && mLastBasalUptimeSec >= 0)
                                          ? std::max<int64_t>(0, nowUptime - mLastBasalUptimeSec)
                                          : -1;
        tickResult = mBasalScheduler.tick(now, mSafetySupervisor.getLimits().maxBasalRateUph, maxElapsedSec);
        if (now > 0)
        {
            mLastBasalUptimeSec = nowUptime;
        }
        if (tickResult.unitsToDeliver > 0.0f)
        {
            if (mStopGeneration.load(std::memory_order_acquire) != stopGeneration)
            {
                mBasalScheduler.refundUnits(tickResult.unitsToDeliver);
                decision = SafetyDecision{false, SafetyRejectReason::PUMP_BUSY, std::nullopt};
            }
            else
            {
                decision = mSafetySupervisor.evaluateBasalMicroBolus(tickResult.unitsToDeliver, now);
                if (!decision.allowed)
                {
                    if (decision.reason == SafetyRejectReason::PUMP_BUSY)
                    {
                        mBasalScheduler.refundUnits(tickResult.unitsToDeliver);
                    }
                    else
                    {
                        (void)mLedger.appendLog(LedgerEventType::BASAL_MISSED, tickResult.unitsToDeliver,
                                                static_cast<uint16_t>(decision.reason), now);
                    }
                }
                else
                {
                    const float startReservoir = mSafetySupervisor.getReservoirLevelUnits();
                    const int ledgerRc =
                        mLedger.beginDelivery(DeliveryKind::BASAL, tickResult.unitsToDeliver, startReservoir, now);
                    if (ledgerRc != 0)
                    {
                        decision =
                            SafetyDecision{false, SafetyRejectReason::STORAGE_ERROR, AnnunciationType::SYSTEM_ISSUE};
                    }
                    else if (mStopGeneration.load(std::memory_order_acquire) != stopGeneration)
                    {
                        (void)mLedger.commitDelivery(0.0f, startReservoir, true, now);
                        mBasalScheduler.refundUnits(tickResult.unitsToDeliver);
                        decision = SafetyDecision{false, SafetyRejectReason::PUMP_BUSY, std::nullopt};
                    }
                    else
                    {
                        mSafetySupervisor.setActiveMode(PumpActiveMode::DELIVERING_BASAL);
                        shouldDeliver = true;
                    }
                }
            }
        }
    }

    if (tickResult.tbrExpired || clockSync.tbrCanceled)
    {
        mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::TBR_OVER, false});
    }
    if (tickResult.clockJumpDetected || clockSync.jumpLatched)
    {
        mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::DATE_TIME_ISSUE, false});
    }

    if (tickResult.unitsToDeliver > 0.0f)
    {
        if (shouldDeliver)
        {
            mPumpDevice.onBolusRequest(tickResult.unitsToDeliver, now);
            if (mStopGeneration.load(std::memory_order_acquire) != stopGeneration)
            {
                mPumpDevice.onStopBolusRequest();
            }
        }
        else if (decision.reason != SafetyRejectReason::PUMP_BUSY)
        {
            emitRejection(decision, tickResult.unitsToDeliver);
        }
    }
}

void PumpService::syncPlungerStateToLedger()
{
    PlungerState state = mLedger.getPlungerState();
    state.reservoirAttached = mSafetySupervisor.isReservoirAttached();
    state.reservoirKnown = mSafetySupervisor.isReservoirLevelKnown();
    state.reservoirUnits = mSafetySupervisor.getReservoirLevelUnits();
    state.primed = mSafetySupervisor.isPrimed();
    (void)mLedger.savePlungerState(state);
}

void PumpService::pumpStatusUpdate(const PumpStatus &status)
{
    bool emitReconcileAlert = false;
    {
        MutexGuard lock(mMutex);
        const bool wasAttached = mSafetySupervisor.isReservoirAttached();
        const bool wasPrimed = mSafetySupervisor.isPrimed();

        const bool attached = status.reservoirAttached.value_or(wasAttached);
        const bool levelKnown = status.reservoirLevel.has_value() ? true : mSafetySupervisor.isReservoirLevelKnown();
        const float levelUnits = status.reservoirLevel.has_value() ? status.reservoirLevel->toFloat()
                                                                   : mSafetySupervisor.getReservoirLevelUnits();

        if (mLedger.hasPendingReconciliation() && mSafetySupervisor.getActiveMode() == PumpActiveMode::IDLE &&
            status.reservoirLevel.has_value())
        {
            const ReconciliationResult rec = mLedger.reconcileAfterReboot(levelUnits, mClock.now());
            if (rec.hadInFlight && !rec.alreadyCommitted)
            {
                LOG_WRN("Reconciled interrupted delivery after reboot: %.2f U / %.2f U",
                        static_cast<double>(rec.reconciledUnits), static_cast<double>(rec.requestedUnits));
                emitReconcileAlert = true;
            }
        }

        mSafetySupervisor.setReservoirState(attached, levelKnown, levelUnits);
        if (status.primed.has_value())
        {
            mSafetySupervisor.setPrimed(*status.primed);
        }

        bool statePersisted = false;
        if (status.operationalState.has_value())
        {
            const OperationalState opState = *status.operationalState;
            const PumpActiveMode mode = mSafetySupervisor.getActiveMode();
            if (mode == PumpActiveMode::PRIMING &&
                (opState == OperationalState::READY || opState == OperationalState::STANDBY))
            {
                mSafetySupervisor.setActiveMode(PumpActiveMode::IDLE);
                if (status.primed.value_or(false))
                {
                    (void)mLedger.appendLog(LedgerEventType::PRIME, 0.0f, 0U, mClock.now());
                }
                syncPlungerStateToLedger();
                statePersisted = true;
            }
            else if (mode == PumpActiveMode::RETRACTING &&
                     (opState == OperationalState::READY || opState == OperationalState::STANDBY))
            {
                mSafetySupervisor.setActiveMode(PumpActiveMode::IDLE);
                syncPlungerStateToLedger();
                statePersisted = true;
            }
        }

        if (!statePersisted &&
            (mSafetySupervisor.isReservoirAttached() != wasAttached || mSafetySupervisor.isPrimed() != wasPrimed))
        {
            syncPlungerStateToLedger();
        }
    }

    if (emitReconcileAlert)
    {
        mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::SYSTEM_ISSUE, false});
    }
    mDispatcher.dispatch<PumpStatus>(status);
}

void PumpService::bolusProgressUpdate(const BolusProgressUpdate &update)
{
    LOG_DBG("Bolus progress update: requested %.2f, delivered %.2f, timestamp %lld",
            static_cast<double>(update.requestedAmount), static_cast<double>(update.deliveredAmount),
            static_cast<long long>(update.deliveredTimestamp));

    ClockSyncSideEffects clockSync{};
    {
        MutexGuard lock(mMutex);
        const time_t effectiveTs = (update.deliveredTimestamp > 0) ? update.deliveredTimestamp : mClock.now();
        clockSync = syncPumpClockLocked(effectiveTs);
        if (mLedger.hasPendingReconciliation())
        {
            if (update.completed)
            {
                const bool aborted = (update.deliveredAmount + 1e-4f) < update.requestedAmount;
                const float remainingReservoir =
                    std::max(0.0f, mLedger.getInFlightDelivery().startReservoirUnits - update.deliveredAmount);
                (void)mLedger.commitDelivery(update.deliveredAmount, remainingReservoir, aborted, effectiveTs);
                mSafetySupervisor.setReservoirState(mSafetySupervisor.isReservoirAttached(),
                                                    mSafetySupervisor.isReservoirLevelKnown(), remainingReservoir);
                mSafetySupervisor.setActiveMode(PumpActiveMode::IDLE);
            }
            else
            {
                (void)mLedger.updateInFlightDelivery(update.deliveredAmount, effectiveTs);
            }
        }
        else if (update.completed && (mSafetySupervisor.getActiveMode() == PumpActiveMode::DELIVERING_BOLUS ||
                                      mSafetySupervisor.getActiveMode() == PumpActiveMode::DELIVERING_BASAL))
        {
            mSafetySupervisor.setActiveMode(PumpActiveMode::IDLE);
        }
    }

    if (clockSync.tbrCanceled)
    {
        mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::TBR_OVER, false});
    }
    if (clockSync.jumpLatched)
    {
        mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::DATE_TIME_ISSUE, false});
    }
    mDispatcher.dispatch<BolusProgressUpdate>(update);
}

IPumpDevice &PumpService::getPumpDevice(IPumpDeviceCallback &pumpDeviceCallback)
{
#ifdef CONFIG_IB_PUMP_INSUBOX
    static InsuBoxDevice pumpDevice(pumpDeviceCallback);
#elif defined(CONFIG_IB_PUMP_VIRTUAL)
    static VirtualPumpDevice pumpDevice(pumpDeviceCallback);
#else
#error "No pump device selected, error in config"
#endif
    return pumpDevice;
}

IStorage &PumpService::getDefaultStorage()
{
    static NvsStorage storage("ibd");
    return storage;
}

IClock &PumpService::getDefaultClock()
{
    static SystemClock clock;
    return clock;
}

struct k_work_q &PumpService::getDefaultWorkQueue()
{
    static struct k_work_q workQueue = {};
    static std::atomic<bool> initialized = false;
    if (!initialized.exchange(true, std::memory_order_acq_rel))
    {
        k_work_queue_init(&workQueue);
        static const struct k_work_queue_config workqConfig = {
            .name = "pump_svc_wq",
            .no_yield = false,
            .essential = true,
        };
        k_work_queue_start(&workQueue, sPumpServiceWorkqStack, K_THREAD_STACK_SIZEOF(sPumpServiceWorkqStack),
                           PUMP_SERVICE_WORKQ_PRIORITY, &workqConfig);
    }
    return workQueue;
}
