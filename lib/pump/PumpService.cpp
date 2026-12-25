#include <pump/NvsStorage.h>
#include <pump/PumpService.h>
#include <pump/VirtualPumpDevice.h>
#include <pump/insubox/InsuBoxDevice.h>

#include <algorithm>
#include <cmath>

#define LOG_LEVEL LOG_LEVEL_DBG
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_pump_service);

namespace
{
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
    : PumpService(dispatcher, getPumpDevice(*this), getDefaultStorage(), getDefaultClock())
{
}

PumpService::PumpService(EventDispatcher &dispatcher, IPumpDevice &pumpDevice)
    : PumpService(dispatcher, pumpDevice, getDefaultStorage(), getDefaultClock())
{
}

PumpService::PumpService(EventDispatcher &dispatcher, IPumpDevice &pumpDevice, IStorage &storage, IClock &clock)
    : mDispatcher(dispatcher), mPumpDevice(pumpDevice), mClock(clock), mLedger(storage),
      mSafetySupervisor(mClock, mLedger)
{
    LOG_DBG("PumpService constructor");
    (void)k_mutex_init(&mMutex);

    mBasalWork.service = this;
    k_work_init_delayable(&mBasalWork.work, [](struct k_work *work) {
        auto *dwork = k_work_delayable_from_work(work);
        auto *container = CONTAINER_OF(dwork, BasalWorkContainer, work);
        container->service->tickBasal();
        (void)k_work_reschedule(&container->work, K_SECONDS(BASAL_TICK_INTERVAL_SEC));
    });

    subscribeEvents();
}

PumpService::~PumpService()
{
    struct k_work_sync sync = {};
    (void)k_work_cancel_delayable_sync(&mBasalWork.work, &sync);
}

void PumpService::subscribeEvents()
{
    const bool subBolus =
        mDispatcher.subscribe<BolusRequest>([this](const BolusRequest &request) { handleBolusRequest(request); });
    const bool subStop = mDispatcher.subscribe<StopBolus>([this](const StopBolus &stop) {
        (void)stop;
        handleStopBolus();
    });
    const bool subRetract = mDispatcher.subscribe<RetractRequest>([this](const RetractRequest &retract) {
        (void)retract;
        handleRetractRequest();
    });
    const bool subPrime = mDispatcher.subscribe<PrimeRequest>([this](const PrimeRequest &prime) {
        (void)prime;
        handlePrimeRequest();
    });
    const bool subTbr = mDispatcher.subscribe<TempBasalRequest>(
        [this](const TempBasalRequest &request) { handleTempBasalRequest(request); });
    const bool subCancelTbr = mDispatcher.subscribe<CancelTempBasal>([this](const CancelTempBasal &cancel) {
        (void)cancel;
        handleCancelTempBasal();
    });
    const bool subBasalProfile = mDispatcher.subscribe<BasalProfileUpdate>(
        [this](const BasalProfileUpdate &update) { handleBasalProfileUpdate(update); });
    const bool subLimits = mDispatcher.subscribe<SafetyLimitsUpdate>(
        [this](const SafetyLimitsUpdate &update) { handleSafetyLimitsUpdate(update); });
    const bool subUsb = mDispatcher.subscribe<UsbConnectionStateChanged>(
        [this](const UsbConnectionStateChanged &event) { handleUsbConnectionStateChanged(event); });
    const bool subClockAck = mDispatcher.subscribe<ClockJumpAcknowledge>([this](const ClockJumpAcknowledge &ack) {
        (void)ack;
        handleClockJumpAcknowledge();
    });

    if (!subBolus || !subStop || !subRetract || !subPrime || !subTbr || !subCancelTbr || !subBasalProfile ||
        !subLimits || !subUsb || !subClockAck)
    {
        LOG_ERR("PumpService failed to subscribe to all pump events");
    }
}

void PumpService::init()
{
    LOG_DBG("Initializing PumpService");
    bool initFailed = false;
    {
        MutexGuard lock(mMutex);
        const int ledgerRc = mLedger.init();
        if (ledgerRc != 0)
        {
            LOG_ERR("DeliveryLedger init failed (%d); latching fault lockout", ledgerRc);
            mSafetySupervisor.setFaultLockout(true);
            initFailed = true;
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

    mPumpDevice.init();
    (void)k_work_reschedule(&mBasalWork.work, K_SECONDS(BASAL_TICK_INTERVAL_SEC));
}

void PumpService::emitRejection(const SafetyDecision &decision, float requestedUnits)
{
    mDispatcher.dispatch(SafetyRejectionEvent{decision.reason, requestedUnits});
    if (decision.annunciation.has_value())
    {
        mDispatcher.dispatch(PumpAnnunciationStatus{*decision.annunciation, false});
    }
}

void PumpService::handleBolusRequest(const BolusRequest &request)
{
    LOG_DBG("Bolus request received: %.2f", static_cast<double>(request.amount));
    SafetyDecision decision{};
    bool shouldDeliver = false;
    {
        MutexGuard lock(mMutex);
        decision = mSafetySupervisor.evaluateBolus(request.amount, request.timestamp);
        if (decision.allowed)
        {
            const time_t now = mClock.now();
            const int ledgerRc = mLedger.beginDelivery(DeliveryKind::BOLUS, request.amount,
                                                       mSafetySupervisor.getReservoirLevelUnits(), now);
            if (ledgerRc != 0)
            {
                LOG_ERR("Failed to persist in-flight bolus (%d); blocking actuation", ledgerRc);
                decision = SafetyDecision{false, SafetyRejectReason::STORAGE_ERROR, AnnunciationType::SYSTEM_ISSUE};
            }
            else
            {
                mSafetySupervisor.setActiveMode(PumpActiveMode::DELIVERING_BOLUS);
                shouldDeliver = true;
            }
        }
    }

    if (!shouldDeliver)
    {
        LOG_WRN("Bolus rejected by SafetySupervisor (reason=%u)", static_cast<unsigned>(decision.reason));
        emitRejection(decision, request.amount);
        return;
    }

    mPumpDevice.onBolusRequest(request.amount, request.timestamp);
}

void PumpService::handleStopBolus()
{
    LOG_DBG("Stop bolus request received");
    // Never block emergency stop behind mMutex or flash writes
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

void PumpService::handlePrimeRequest()
{
    LOG_DBG("Prime request received");
    SafetyDecision decision{};
    {
        MutexGuard lock(mMutex);
        decision = mSafetySupervisor.evaluatePrime();
        if (decision.allowed)
        {
            mSafetySupervisor.setActiveMode(PumpActiveMode::PRIMING);
        }
    }

    if (!decision.allowed)
    {
        emitRejection(decision, 0.0f);
        return;
    }

    mPumpDevice.onPrimeRequest();
}

void PumpService::handleTempBasalRequest(const TempBasalRequest &request)
{
    SafetyDecision decision{};
    {
        MutexGuard lock(mMutex);
        const time_t now = mClock.now();
        decision = mSafetySupervisor.evaluateTempBasal(request.rateUph, request.durationMinutes, now);
        if (decision.allowed)
        {
            const float maxRate = mSafetySupervisor.getLimits().maxBasalRateUph;
            if (!mBasalScheduler.startTbr(request.rateUph, request.durationMinutes, now, maxRate))
            {
                decision = SafetyDecision{false, SafetyRejectReason::INVALID_INPUT, std::nullopt};
            }
        }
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

void PumpService::handleUsbConnectionStateChanged(const UsbConnectionStateChanged &event)
{
    bool shouldAbortActive = false;
    {
        MutexGuard lock(mMutex);
        mSafetySupervisor.setUsbConnected(event.connected);
        if (event.connected)
        {
            const PumpActiveMode mode = mSafetySupervisor.getActiveMode();
            shouldAbortActive = (mode == PumpActiveMode::DELIVERING_BOLUS || mode == PumpActiveMode::DELIVERING_BASAL ||
                                 mode == PumpActiveMode::PRIMING);
        }
        else
        {
            mBasalScheduler.resetAnchor();
        }
    }

    if (event.connected)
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
    MutexGuard lock(mMutex);
    const time_t now = mClock.now();
    if (mSafetySupervisor.acknowledgeClockJump(now))
    {
        mBasalScheduler.resetAnchor();
    }
}

void PumpService::tickBasal()
{
    BasalTickResult tickResult{};
    SafetyDecision decision{true, SafetyRejectReason::NONE, std::nullopt};
    bool shouldDeliver = false;
    time_t now = 0;

    {
        MutexGuard lock(mMutex);
        now = mClock.now();
        tickResult = mBasalScheduler.tick(now, mSafetySupervisor.getLimits().maxBasalRateUph);
        if (tickResult.unitsToDeliver > 0.0f)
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
                const int ledgerRc = mLedger.beginDelivery(DeliveryKind::BASAL, tickResult.unitsToDeliver,
                                                           mSafetySupervisor.getReservoirLevelUnits(), now);
                if (ledgerRc != 0)
                {
                    decision = SafetyDecision{false, SafetyRejectReason::STORAGE_ERROR, AnnunciationType::SYSTEM_ISSUE};
                }
                else
                {
                    mSafetySupervisor.setActiveMode(PumpActiveMode::DELIVERING_BASAL);
                    shouldDeliver = true;
                }
            }
        }
    }

    if (tickResult.tbrExpired)
    {
        mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::TBR_OVER, false});
    }
    if (tickResult.clockJumpDetected)
    {
        mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::DATE_TIME_ISSUE, false});
    }

    if (tickResult.unitsToDeliver > 0.0f)
    {
        if (shouldDeliver)
        {
            mPumpDevice.onBolusRequest(tickResult.unitsToDeliver, now);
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

    {
        MutexGuard lock(mMutex);
        const time_t effectiveTs = (update.deliveredTimestamp > 0) ? update.deliveredTimestamp : mClock.now();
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
