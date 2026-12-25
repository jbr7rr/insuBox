#include <pump/NvsStorage.h>
#include <pump/PumpService.h>
#include <pump/VirtualPumpDevice.h>
#include <pump/insubox/InsuBoxDevice.h>

#include <algorithm>
#include <cmath>

#define LOG_LEVEL LOG_LEVEL_DBG
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_pump_service);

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
    subscribeEvents();
}

PumpService::~PumpService() {}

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

    if (!subBolus || !subStop || !subRetract || !subPrime || !subTbr || !subCancelTbr || !subBasalProfile ||
        !subLimits || !subUsb)
    {
        LOG_ERR("PumpService failed to subscribe to all pump events");
    }
}

void PumpService::init()
{
    LOG_DBG("Initializing PumpService");
    const int ledgerRc = mLedger.init();
    if (ledgerRc != 0)
    {
        LOG_ERR("DeliveryLedger init failed (%d); latching fault lockout", ledgerRc);
        mSafetySupervisor.setFaultLockout(true);
        mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::SYSTEM_ISSUE, false});
    }

    (void)mSafetySupervisor.setLimits(mLedger.getSafetyLimits());
    (void)mBasalScheduler.setProfile(mLedger.getBasalProfile(), mSafetySupervisor.getLimits().maxBasalRateUph);
    mBasalScheduler.resetAnchor();

    const PlungerState &plunger = mLedger.getPlungerState();
    mSafetySupervisor.setReservoirState(plunger.reservoirAttached, plunger.reservoirKnown, plunger.reservoirUnits);
    mSafetySupervisor.setPrimed(plunger.primed);

    mPumpDevice.init();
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
    const SafetyDecision decision = mSafetySupervisor.evaluateBolus(request.amount, request.timestamp);
    if (!decision.allowed)
    {
        LOG_WRN("Bolus rejected by SafetySupervisor (reason=%u)", static_cast<unsigned>(decision.reason));
        emitRejection(decision, request.amount);
        return;
    }

    const time_t now = mClock.now();
    const int ledgerRc =
        mLedger.beginDelivery(DeliveryKind::BOLUS, request.amount, mSafetySupervisor.getReservoirLevelUnits(), now);
    if (ledgerRc != 0)
    {
        LOG_ERR("Failed to persist in-flight bolus (%d); blocking actuation", ledgerRc);
        emitRejection(SafetyDecision{false, SafetyRejectReason::STORAGE_ERROR, AnnunciationType::SYSTEM_ISSUE},
                      request.amount);
        return;
    }

    mSafetySupervisor.setActiveMode(PumpActiveMode::DELIVERING_BOLUS);
    mPumpDevice.onBolusRequest(request.amount, request.timestamp);
}

void PumpService::handleStopBolus()
{
    LOG_DBG("Stop bolus request received");
    const SafetyDecision decision = mSafetySupervisor.evaluateStop();
    if (decision.allowed)
    {
        mPumpDevice.onStopBolusRequest();
    }
}

void PumpService::handleRetractRequest()
{
    LOG_DBG("Retract request received");
    const SafetyDecision decision = mSafetySupervisor.evaluateRetract();
    if (!decision.allowed)
    {
        emitRejection(decision, 0.0f);
        return;
    }

    mSafetySupervisor.setActiveMode(PumpActiveMode::RETRACTING);
    mSafetySupervisor.setPrimed(false);
    syncPlungerStateToLedger();
    (void)mLedger.appendLog(LedgerEventType::RETRACT, 0.0f, 0U, mClock.now());
    mPumpDevice.onRetractRequest();
}

void PumpService::handlePrimeRequest()
{
    LOG_DBG("Prime request received");
    const SafetyDecision decision = mSafetySupervisor.evaluatePrime();
    if (!decision.allowed)
    {
        emitRejection(decision, 0.0f);
        return;
    }

    mSafetySupervisor.setActiveMode(PumpActiveMode::PRIMING);
    mPumpDevice.onPrimeRequest();
}

void PumpService::handleTempBasalRequest(const TempBasalRequest &request)
{
    const time_t now = mClock.now();
    const float effectiveRate =
        request.isPercentage
            ? (mBasalScheduler.getScheduledRateAt(now) * (static_cast<float>(request.percentage) / 100.0f))
            : request.rateUph;

    const SafetyDecision decision = mSafetySupervisor.evaluateTempBasal(effectiveRate, request.durationMinutes, now);
    if (!decision.allowed)
    {
        emitRejection(decision, effectiveRate);
        return;
    }

    const float maxRate = mSafetySupervisor.getLimits().maxBasalRateUph;
    const bool started =
        request.isPercentage
            ? mBasalScheduler.startPercentageTbr(request.percentage, request.durationMinutes, now, maxRate)
            : mBasalScheduler.startAbsoluteTbr(request.rateUph, request.durationMinutes, now, maxRate);
    if (!started)
    {
        emitRejection(SafetyDecision{false, SafetyRejectReason::INVALID_INPUT, std::nullopt}, effectiveRate);
    }
}

void PumpService::handleCancelTempBasal()
{
    mBasalScheduler.cancelTbr();
    mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::TBR_CANCELED, false});
}

void PumpService::handleBasalProfileUpdate(const BasalProfileUpdate &update)
{
    const SafetyDecision decision = mSafetySupervisor.evaluateBasalProfile(update.profile);
    if (!decision.allowed)
    {
        emitRejection(decision, 0.0f);
        return;
    }

    const int rc = mLedger.saveBasalProfile(update.profile);
    if (rc != 0)
    {
        emitRejection(SafetyDecision{false, SafetyRejectReason::STORAGE_ERROR, AnnunciationType::SYSTEM_ISSUE}, 0.0f);
        return;
    }

    (void)mBasalScheduler.setProfile(update.profile, mSafetySupervisor.getLimits().maxBasalRateUph);
}

void PumpService::handleSafetyLimitsUpdate(const SafetyLimitsUpdate &update)
{
    if (!update.limits.isValid())
    {
        emitRejection(SafetyDecision{false, SafetyRejectReason::INVALID_INPUT, std::nullopt}, 0.0f);
        return;
    }

    const int rc = mLedger.saveSafetyLimits(update.limits);
    if (rc != 0)
    {
        emitRejection(SafetyDecision{false, SafetyRejectReason::STORAGE_ERROR, AnnunciationType::SYSTEM_ISSUE}, 0.0f);
        return;
    }

    (void)mSafetySupervisor.setLimits(update.limits);
}

void PumpService::handleUsbConnectionStateChanged(const UsbConnectionStateChanged &event)
{
    mSafetySupervisor.setUsbConnected(event.connected);
    if (event.connected)
    {
        LOG_WRN("USB-C connected: wear interlock engaged");
    }
}

void PumpService::tickBasal()
{
    const time_t now = mClock.now();
    const BasalTickResult tickResult = mBasalScheduler.tick(now);

    if (tickResult.tbrExpired)
    {
        mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::TBR_OVER, false});
    }
    if (tickResult.clockJumpDetected)
    {
        mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::DATE_TIME_ISSUE, false});
    }

    if (tickResult.unitsToDeliver <= 0.0f)
    {
        return;
    }

    const SafetyDecision decision = mSafetySupervisor.evaluateBasalMicroBolus(tickResult.unitsToDeliver, now);
    if (!decision.allowed)
    {
        emitRejection(decision, tickResult.unitsToDeliver);
        return;
    }

    const int ledgerRc = mLedger.beginDelivery(DeliveryKind::BASAL, tickResult.unitsToDeliver,
                                               mSafetySupervisor.getReservoirLevelUnits(), now);
    if (ledgerRc != 0)
    {
        emitRejection(SafetyDecision{false, SafetyRejectReason::STORAGE_ERROR, AnnunciationType::SYSTEM_ISSUE},
                      tickResult.unitsToDeliver);
        return;
    }

    mSafetySupervisor.setActiveMode(PumpActiveMode::DELIVERING_BASAL);
    mPumpDevice.onBolusRequest(tickResult.unitsToDeliver, now);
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
    const bool attached = status.reservoirAttached.value_or(mSafetySupervisor.isReservoirAttached());
    const bool levelKnown = status.reservoirLevel.has_value() ? true : mSafetySupervisor.isReservoirLevelKnown();
    const float levelUnits = status.reservoirLevel.has_value() ? status.reservoirLevel->toFloat()
                                                               : mSafetySupervisor.getReservoirLevelUnits();

    if (mLedger.hasPendingReconciliation() && mSafetySupervisor.getActiveMode() == PumpActiveMode::IDLE &&
        status.reservoirLevel.has_value())
    {
        const ReconciliationResult rec = mLedger.reconcileAfterReboot(levelUnits, mClock.now());
        if (rec.hadInFlight)
        {
            LOG_WRN("Reconciled interrupted delivery after reboot: %.2f U / %.2f U",
                    static_cast<double>(rec.reconciledUnits), static_cast<double>(rec.requestedUnits));
            mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::SYSTEM_ISSUE, false});
        }
    }

    mSafetySupervisor.setReservoirState(attached, levelKnown, levelUnits);

    if (status.operationalState.has_value())
    {
        const OperationalState opState = *status.operationalState;
        const PumpActiveMode mode = mSafetySupervisor.getActiveMode();
        if (mode == PumpActiveMode::PRIMING && opState == OperationalState::READY)
        {
            mSafetySupervisor.setPrimed(true);
            mSafetySupervisor.setActiveMode(PumpActiveMode::IDLE);
            syncPlungerStateToLedger();
            (void)mLedger.appendLog(LedgerEventType::PRIME, 0.0f, 0U, mClock.now());
        }
        else if (mode == PumpActiveMode::RETRACTING &&
                 (opState == OperationalState::READY || opState == OperationalState::STANDBY))
        {
            mSafetySupervisor.setActiveMode(PumpActiveMode::IDLE);
            syncPlungerStateToLedger();
        }
    }

    mDispatcher.dispatch<PumpStatus>(status);
}

void PumpService::bolusProgressUpdate(const BolusProgressUpdate &update)
{
    LOG_DBG("Bolus progress update: requested %.2f, delivered %.2f, timestamp %lld",
            static_cast<double>(update.requestedAmount), static_cast<double>(update.deliveredAmount),
            static_cast<long long>(update.deliveredTimestamp));

    const time_t effectiveTs = (update.deliveredTimestamp > 0) ? update.deliveredTimestamp : mClock.now();
    if (mLedger.hasPendingReconciliation())
    {
        if (update.completed)
        {
            const bool aborted = (update.deliveredAmount + 1e-4f) < update.requestedAmount;
            const float remainingReservoir =
                std::max(0.0f, mSafetySupervisor.getReservoirLevelUnits() - update.deliveredAmount);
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
