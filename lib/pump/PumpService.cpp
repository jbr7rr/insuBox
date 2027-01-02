#include <control/CtsEnums.h>
#include <pump/PumpService.h>
#include <utils/ZmsStorage.h>

#ifdef CONFIG_IB_PUMP_INSUBOX
#include <pump/insubox/InsuBoxDevice.h>
#elif defined(CONFIG_IB_PUMP_VIRTUAL)
#include <pump/VirtualPumpDevice.h>
#endif

#include <algorithm>
#include <atomic>
#include <cmath>

#define LOG_LEVEL LOG_LEVEL_DBG
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_pump_service);

namespace
{
    constexpr SafetyDecision ACCEPTED{true, SafetyRejectReason::NONE, std::nullopt};
    constexpr SafetyDecision STORAGE_REJECTION{false, SafetyRejectReason::STORAGE_ERROR,
                                               AnnunciationType::SYSTEM_ISSUE};

    constexpr SafetyDecision refuse(SafetyRejectReason reason)
    {
        return SafetyDecision{false, reason, std::nullopt};
    }

    constexpr size_t PUMP_SERVICE_WORKQ_STACK_SIZE = 4096U;
    constexpr int PUMP_SERVICE_WORKQ_PRIORITY = 5;
    constexpr int STARTUP_TIMEOUT_SEC = 5;

    K_THREAD_STACK_DEFINE(sPumpServiceWorkqStack, PUMP_SERVICE_WORKQ_STACK_SIZE);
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
    k_msgq_init(&mCommandQueue, reinterpret_cast<char *>(mCommandQueueBuf), sizeof(ServiceCommand),
                COMMAND_QUEUE_DEPTH);
    k_msgq_init(&mHistoryPageQueue, reinterpret_cast<char *>(mHistoryPageQueueBuf), sizeof(RequestHistoryPage),
                HISTORY_PAGE_QUEUE_DEPTH);

    (void)k_sem_init(&mInitDone, 0, 1);
    mInitWork.service = this;
    k_work_init(&mInitWork.work, handleInitWork);

    mCommandWork.service = this;
    k_work_init(&mCommandWork.work, handleCommandWork);

    mHmiAudioWork.service = this;
    k_work_init(&mHmiAudioWork.work, [](struct k_work *work) {
        auto *container = CONTAINER_OF(work, CommandWorkContainer, work);
        container->service->processHmiAudioWork();
    });

    mSnapshotWork.service = this;
    k_work_init(&mSnapshotWork.work, [](struct k_work *work) {
        auto *container = CONTAINER_OF(work, CommandWorkContainer, work);
        container->service->handleStateRequest();
    });

    mHistoryPageWork.service = this;
    k_work_init(&mHistoryPageWork.work, [](struct k_work *work) {
        auto *container = CONTAINER_OF(work, CommandWorkContainer, work);
        container->service->processHistoryPageWork();
    });

    mUsbWork.service = this;
    k_work_init(&mUsbWork.work, [](struct k_work *work) {
        auto *container = CONTAINER_OF(work, CommandWorkContainer, work);
        container->service->handleUsbStateSync();
    });

    mFaultWork.service = this;
    k_work_init(&mFaultWork.work, [](struct k_work *work) {
        auto *container = CONTAINER_OF(work, CommandWorkContainer, work);
        container->service->handlePendingHardwareFaults();
    });

    mStopTherapyWork.service = this;
    k_work_init(&mStopTherapyWork.work, [](struct k_work *work) {
        auto *container = CONTAINER_OF(work, CommandWorkContainer, work);
        container->service->handleStopTherapySync();
    });

    mBasalWork.service = this;
    k_work_init_delayable(&mBasalWork.work, [](struct k_work *work) {
        auto *dwork = k_work_delayable_from_work(work);
        auto *container = CONTAINER_OF(dwork, BasalWorkContainer, work);
        container->service->tickBasal();
        container->service->armBasalTick();
    });

    mAudioWork.service = this;
    k_work_init_delayable(&mAudioWork.work, [](struct k_work *work) {
        auto *dwork = k_work_delayable_from_work(work);
        auto *container = CONTAINER_OF(dwork, BasalWorkContainer, work);
        container->service->tickAudio();
    });

    subscribeEvents();
}

PumpService::~PumpService()
{
    struct k_work_sync sync = {};
    (void)k_work_cancel_sync(&mInitWork.work, &sync);
    (void)k_work_cancel_delayable_sync(&mAudioWork.work, &sync);
    (void)k_work_cancel_delayable_sync(&mBasalWork.work, &sync);
    k_msgq_purge(&mCommandQueue);
    k_msgq_purge(&mHistoryPageQueue);
    mPendingHmiAudioTone.store(NO_PENDING_HMI_TONE, std::memory_order_release);
    (void)k_work_queue_drain(&mWorkQueue, false);
    // Drained work (e.g., fault/USB) may re-arm delayable audio/basal timers; cancel them again before destruction.
    (void)k_work_cancel_delayable_sync(&mAudioWork.work, &sync);
    (void)k_work_cancel_delayable_sync(&mBasalWork.work, &sync);
}

void PumpService::flushCommands()
{
    for (uint8_t pass = 0U; pass < 8U; ++pass)
    {
        (void)k_work_queue_drain(&mWorkQueue, false);
        const bool anyQueued = (k_msgq_num_used_get(&mCommandQueue) > 0U) ||
                               (k_msgq_num_used_get(&mHistoryPageQueue) > 0U) ||
                               (mPendingHmiAudioTone.load(std::memory_order_acquire) != NO_PENDING_HMI_TONE);
        if (!anyQueued)
        {
            break;
        }
    }
}

bool PumpService::acceptsCommand(CommandType type) const
{
    const auto state = mStartupState.load();
    if (state != StartupState::RECOVERY_REQUIRED)
    {
        return state == StartupState::READY;
    }
    switch (type)
    {
    case CommandType::STORAGE_FAULT_RESET:
    case CommandType::ALARM_ACK:
    case CommandType::ALARM_SNOOZE:
    case CommandType::BASAL_TEMPLATE_READ:
    case CommandType::CLOCK_JUMP_ACK:
    case CommandType::SET_TIME_ZONE:
    case CommandType::PHONE_TIME_ZONE_REPORT:
    case CommandType::REFUSE_PHONE_TIME_ZONE:
    case CommandType::SET_CONFIRM_PHONE_TIME_ZONE:
    case CommandType::ANNUNCIATION_ID_BASE_UPDATED:
        return true;
    default:
        return false;
    }
}

void PumpService::enqueueCommand(const ServiceCommand &cmd)
{
    if (!acceptsCommand(cmd.type))
    {
        mDispatcher.dispatch(SafetyRejectionEvent{SafetyRejectReason::FAULT_LOCKOUT, 0.0f});
        refuseCommand(cmd, SafetyRejectReason::FAULT_LOCKOUT);
        return;
    }
    ServiceCommand stamped = cmd;
    stamped.stopGeneration = mStopGeneration.load(std::memory_order_acquire);
    stamped.receivedUptimeSec = mClock.uptimeSeconds();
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
        if (cmd.type != CommandType::BASAL_TEMPLATE_READ)
        {
            mDispatcher.dispatch(SafetyRejectionEvent{SafetyRejectReason::PUMP_BUSY, requestedUnits});
        }
        refuseCommand(cmd, SafetyRejectReason::PUMP_BUSY);
        return;
    }

    const int submitRc = k_work_submit_to_queue(&mWorkQueue, &mCommandWork.work);
    if (submitRc < 0)
    {
        LOG_ERR("Failed to submit PumpService command work: %d", submitRc);
    }
}

void PumpService::enqueueCommand(CommandType type)
{
    ServiceCommand cmd{};
    cmd.type = type;
    enqueueCommand(cmd);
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

void PumpService::processHmiAudioWork()
{
    const uint8_t tone = mPendingHmiAudioTone.exchange(NO_PENDING_HMI_TONE, std::memory_order_acq_rel);
    if (tone != NO_PENDING_HMI_TONE)
    {
        handleHmiAudioRequest(HmiAudioRequest{static_cast<AudioTone>(tone)});
    }
}

void PumpService::processHistoryPageWork()
{
    RequestHistoryPage request{};
    if (k_msgq_get(&mHistoryPageQueue, &request, K_NO_WAIT) == 0)
    {
        handleHistoryPageRequest(request);
    }
}

bool PumpService::isExpiredPhoneRequest(const ServiceCommand &cmd) const
{
    RequestSource source = RequestSource::OTHER;
    switch (cmd.type)
    {
    case CommandType::TEMP_BASAL_REQUEST:
        source = cmd.payload.tempBasal.request.source;
        break;
    case CommandType::CANCEL_TEMP_BASAL:
    case CommandType::RESUME_THERAPY:
        source = cmd.payload.request.source;
        break;
    case CommandType::BASAL_PROFILE_UPDATE:
        source = cmd.payload.basalProfile.request.source;
        break;
    case CommandType::BASAL_TEMPLATE_ACTIVATE:
        source = cmd.payload.basalTemplateActivate.request.source;
        break;
    case CommandType::BASAL_TEMPLATE_RESET:
        source = cmd.payload.basalTemplateReset.request.source;
        break;
    case CommandType::BASAL_TEMPLATE_READ:
        source = cmd.payload.basalTemplateRead.request.source;
        break;
    case CommandType::ALARM_ACK:
        source = cmd.payload.alarmAck.request.source;
        break;
    case CommandType::ALARM_SNOOZE:
        source = cmd.payload.alarmSnooze.request.source;
        break;
    default:
        break; // A bolus is checked right before it starts
    }
    return source == RequestSource::PHONE && mClock.uptimeSeconds() > cmd.receivedUptimeSec + MAX_REQUEST_WAIT_SEC;
}

void PumpService::dispatchCommand(const ServiceCommand &cmd)
{
    if (isExpiredPhoneRequest(cmd))
    {
        refuseCommand(cmd, SafetyRejectReason::REQUEST_TOO_OLD);
        return;
    }
    const StartConditions conditions{cmd.stopGeneration, cmd.receivedUptimeSec + MAX_REQUEST_WAIT_SEC};
    switch (cmd.type)
    {
    case CommandType::BOLUS_REQUEST:
        handleBolusRequest(cmd.payload.bolus, StartConditions{conditions.stopGeneration, conditions.latestUptimeSec,
                                                              cmd.payload.bolus.activationType});
        break;
    case CommandType::RETRACT_REQUEST:
        handleRetractRequest(cmd.stopGeneration);
        break;
    case CommandType::PRIME_REQUEST:
        handlePrimeRequest(cmd.stopGeneration);
        break;
    case CommandType::CALIBRATE_REQUEST:
        handleCalibrateRequest(cmd.stopGeneration);
        break;
    case CommandType::TEMP_BASAL_REQUEST:
        handleTempBasalRequest(cmd.payload.tempBasal);
        break;
    case CommandType::CANCEL_TEMP_BASAL:
        handleCancelTempBasal(cmd.payload.request);
        break;
    case CommandType::RESUME_THERAPY:
        handleResumeTherapy(cmd.payload.request, conditions);
        break;
    case CommandType::BASAL_PROFILE_UPDATE:
        handleBasalProfileUpdate(cmd.payload.basalProfile);
        break;
    case CommandType::BASAL_TEMPLATE_ACTIVATE:
        handleBasalTemplateActivate(cmd.payload.basalTemplateActivate);
        break;
    case CommandType::BASAL_TEMPLATE_RESET:
        handleBasalTemplateReset(cmd.payload.basalTemplateReset);
        break;
    case CommandType::BASAL_TEMPLATE_READ:
        handleBasalTemplateRead(cmd.payload.basalTemplateRead);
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
    case CommandType::ALARM_ACK:
        handleAlarmAcknowledge(cmd.payload.alarmAck, cmd.hasExpectedAnnunciationSequence,
                               cmd.expectedAnnunciationSequence);
        break;
    case CommandType::ALARM_SNOOZE:
        handleAlarmSnooze(cmd.payload.alarmSnooze, cmd.hasExpectedAnnunciationSequence,
                          cmd.expectedAnnunciationSequence);
        break;
    case CommandType::CLEAR_OCCLUSION_FAULT:
        handleClearPersistedFault(FaultLockoutFlags::OCCLUSION, AnnunciationType::OCCLUSION_DETECTED);
        break;
    case CommandType::CLEAR_HARDWARE_FAULT:
        handleClearPersistedFault(FaultLockoutFlags::HARDWARE, AnnunciationType::MECHANICAL_ISSUE);
        break;
    case CommandType::CLEAR_MAGNETIC_FAULT:
        handleClearMagneticFault();
        break;
    case CommandType::SET_TIME_ZONE:
    case CommandType::PHONE_TIME_ZONE_REPORT:
    case CommandType::REFUSE_PHONE_TIME_ZONE:
    case CommandType::SET_CONFIRM_PHONE_TIME_ZONE:
        handleTimeZoneCommand(cmd);
        break;
    case CommandType::ANNUNCIATION_ID_BASE_UPDATED:
        handleAnnunciationIdBaseUpdated(cmd.payload.annunciationIdBase);
        break;
#ifdef CONFIG_IB_SHELL
    case CommandType::CLEAR_ACTIVE_BASAL_TEMPLATE:
        handleClearActiveBasalTemplate();
        break;
#endif
    default:
        LOG_ERR("Unknown PumpService command type: %u", static_cast<unsigned>(cmd.type));
        break;
    }
}

void PumpService::subscribeEvents()
{
    bool ok = true;
    ok = mDispatcher.subscribe<BolusRequest>([this](const BolusRequest &request) {
        ServiceCommand cmd{};
        cmd.type = CommandType::BOLUS_REQUEST;
        cmd.payload.bolus = request;
        enqueueCommand(cmd);
    }) && ok;
    ok = mDispatcher.subscribe<StopBolus>([this](const StopBolus &) { handleStopBolus(); }) && ok;
    ok = mDispatcher.subscribe<RequestHistoryPage>([this](const RequestHistoryPage &request) {
        if (k_msgq_put(&mHistoryPageQueue, &request, K_NO_WAIT) != 0)
        {
            mDispatcher.dispatch(HistoryPage{request.firstSequence}); // No alarm: the phone can ask again
            return;
        }
        const int submitRc = k_work_submit_to_queue(&mWorkQueue, &mHistoryPageWork.work);
        if (submitRc < 0)
        {
            LOG_ERR("Failed to submit history page work: %d", submitRc);
        }
    }) && ok;
    ok = mDispatcher.subscribe<RetractRequest>([this](const RetractRequest &) {
        enqueueCommand(CommandType::RETRACT_REQUEST);
    }) && ok;
    ok = mDispatcher.subscribe<PrimeRequest>([this](const PrimeRequest &) {
        enqueueCommand(CommandType::PRIME_REQUEST);
    }) && ok;
    ok = mDispatcher.subscribe<CalibrateRequest>([this](const CalibrateRequest &) {
        enqueueCommand(CommandType::CALIBRATE_REQUEST);
    }) && ok;
    ok = mDispatcher.subscribe<TempBasalRequest>([this](const TempBasalRequest &request) {
        ServiceCommand cmd{};
        cmd.type = CommandType::TEMP_BASAL_REQUEST;
        cmd.payload.tempBasal = request;
        enqueueCommand(cmd);
    }) && ok;
    ok = mDispatcher.subscribe<BasalProfileUpdate>([this](const BasalProfileUpdate &update) {
        ServiceCommand cmd{};
        cmd.type = CommandType::BASAL_PROFILE_UPDATE;
        cmd.payload.basalProfile = update;
        enqueueCommand(cmd);
    }) && ok;
    ok = mDispatcher.subscribe<BasalTemplateActivate>([this](const BasalTemplateActivate &request) {
        ServiceCommand cmd{};
        cmd.type = CommandType::BASAL_TEMPLATE_ACTIVATE;
        cmd.payload.basalTemplateActivate = request;
        enqueueCommand(cmd);
    }) && ok;
    ok = mDispatcher.subscribe<BasalTemplateReset>([this](const BasalTemplateReset &request) {
        ServiceCommand cmd{};
        cmd.type = CommandType::BASAL_TEMPLATE_RESET;
        cmd.payload.basalTemplateReset = request;
        enqueueCommand(cmd);
    }) && ok;
    ok = mDispatcher.subscribe<BasalTemplateRead>([this](const BasalTemplateRead &request) {
        ServiceCommand cmd{};
        cmd.type = CommandType::BASAL_TEMPLATE_READ;
        cmd.payload.basalTemplateRead = request;
        enqueueCommand(cmd);
    }) && ok;
    ok = mDispatcher.subscribe<SafetyLimitsUpdate>([this](const SafetyLimitsUpdate &update) {
        ServiceCommand cmd{};
        cmd.type = CommandType::SAFETY_LIMITS_UPDATE;
        cmd.payload.safetyLimits = update;
        enqueueCommand(cmd);
    }) && ok;
    ok = mDispatcher.subscribe<UsbConnectionStateChanged>([this](const UsbConnectionStateChanged &event) {
        // Update atomic flag immediately so a full command queue can never drop the wear-interlock,
        // and stop any active delivery/priming immediately without waiting for the worker or flash I/O.
        mUsbConnected.store(event.connected, std::memory_order_release);
        if (event.connected)
        {
            mStopGeneration.fetch_add(1U, std::memory_order_acq_rel);
            if (mDeliveryOrPrimeActive.load(std::memory_order_acquire))
            {
                mUsbAbortObserved.store(true, std::memory_order_release);
                mPumpDevice.onStopBolusRequest();
            }
        }
        const int submitRc = k_work_submit_to_queue(&mWorkQueue, &mUsbWork.work);
        if (submitRc < 0)
        {
            LOG_ERR("Failed to submit USB state sync work: %d", submitRc);
        }
    }) && ok;
    ok = mDispatcher.subscribe<ClockJumpAcknowledge>([this](const ClockJumpAcknowledge &) {
        enqueueCommand(CommandType::CLOCK_JUMP_ACK);
    }) && ok;
    ok = mDispatcher.subscribe<StorageFaultReset>([this](const StorageFaultReset &) {
        enqueueCommand(CommandType::STORAGE_FAULT_RESET);
    }) && ok;
    ok = mDispatcher.subscribe<RequestPumpState>([this](const RequestPumpState &) {
        const int submitRc = k_work_submit_to_queue(&mWorkQueue, &mSnapshotWork.work);
        if (submitRc < 0)
        {
            LOG_ERR("Failed to submit snapshot work: %d", submitRc);
        }
    }) && ok;
    ok = mDispatcher.subscribe<AlarmAcknowledge>([this](const AlarmAcknowledge &ack) {
        const std::optional<uint16_t> seq = lookupAnnunciationSequence(ack.annunciation);
        if (!seq.has_value())
        {
            answer(ack.request, RequestKind::ALARM_ACK, refuse(SafetyRejectReason::NO_ACTIVE_ANNUNCIATION));
            return;
        }
        ServiceCommand cmd{};
        cmd.type = CommandType::ALARM_ACK;
        cmd.payload.alarmAck = ack;
        cmd.hasExpectedAnnunciationSequence = true;
        cmd.expectedAnnunciationSequence = *seq;
        enqueueCommand(cmd);
    }) && ok;
    ok = mDispatcher.subscribe<AlarmSnooze>([this](const AlarmSnooze &snooze) {
        const std::optional<uint16_t> seq = lookupAnnunciationSequence(snooze.annunciation);
        if (!seq.has_value())
        {
            answer(snooze.request, RequestKind::ALARM_SNOOZE, refuse(SafetyRejectReason::NO_ACTIVE_ANNUNCIATION));
            return;
        }
        ServiceCommand cmd{};
        cmd.type = CommandType::ALARM_SNOOZE;
        cmd.payload.alarmSnooze = snooze;
        cmd.hasExpectedAnnunciationSequence = true;
        cmd.expectedAnnunciationSequence = *seq;
        enqueueCommand(cmd);
    }) && ok;
    ok = mDispatcher.subscribe<HmiAudioRequest>([this](const HmiAudioRequest &req) {
        mPendingHmiAudioTone.store(static_cast<uint8_t>(req.tone), std::memory_order_release);
        const int submitRc = k_work_submit_to_queue(&mWorkQueue, &mHmiAudioWork.work);
        if (submitRc < 0)
        {
            LOG_ERR("Failed to submit HMI audio work: %d", submitRc);
        }
    }) && ok;
    ok = mDispatcher.subscribe<ClearOcclusionFault>([this](const ClearOcclusionFault &) {
        enqueueCommand(CommandType::CLEAR_OCCLUSION_FAULT);
    }) && ok;
    ok = mDispatcher.subscribe<ClearHardwareFault>([this](const ClearHardwareFault &) {
        enqueueCommand(CommandType::CLEAR_HARDWARE_FAULT);
    }) && ok;
    ok = mDispatcher.subscribe<ClearMagneticFault>([this](const ClearMagneticFault &) {
        enqueueCommand(CommandType::CLEAR_MAGNETIC_FAULT);
    }) && ok;
    ok = mDispatcher.subscribe<PumpFaultEvent>([this](const PumpFaultEvent &fault) {
        hardwareFaultDetected(fault.fault);
    }) && ok;
    ok = mDispatcher.subscribe<PumpAnnunciationStatus>([this](const PumpAnnunciationStatus &status) {
        handleAnnunciationAudio(status);
    }) && ok;
    ok = mDispatcher.subscribe<AnnunciationIdBaseUpdated>([this](const AnnunciationIdBaseUpdated &event) {
        if (!acceptsCommand(CommandType::ANNUNCIATION_ID_BASE_UPDATED))
        {
            return;
        }
        ServiceCommand cmd{};
        cmd.type = CommandType::ANNUNCIATION_ID_BASE_UPDATED;
        cmd.payload.annunciationIdBase = event.firstId;
        enqueueCommand(cmd);
    }) && ok;
    ok = subscribeTimeEvents() && ok;
    subscribeTherapyEvents(ok);

    if (!ok)
    {
        LOG_ERR("PumpService failed to subscribe to all pump events");
    }
}

void PumpService::subscribeTherapyEvents(bool &ok)
{
    ok = mDispatcher.subscribe<CancelTempBasal>([this](const CancelTempBasal &request) {
        ServiceCommand cmd{};
        cmd.type = CommandType::CANCEL_TEMP_BASAL;
        cmd.payload.request = request.request;
        enqueueCommand(cmd);
    }) && ok;
    ok = mDispatcher.subscribe<ResumeTherapy>([this](const ResumeTherapy &request) {
        ServiceCommand cmd{};
        cmd.type = CommandType::RESUME_THERAPY;
        cmd.payload.request = request.request;
        enqueueCommand(cmd);
    }) && ok;
    ok = mDispatcher.subscribe<CancelBolus>([this](const CancelBolus &request) { handleCancelBolus(request); }) && ok;
    ok = mDispatcher.subscribe<StopTherapy>([this](const StopTherapy &request) { handleStopTherapy(request); }) && ok;
#ifdef CONFIG_IB_SHELL
    ok = mDispatcher.subscribe<ClearActiveBasalTemplate>([this](const ClearActiveBasalTemplate &) {
        enqueueCommand(CommandType::CLEAR_ACTIVE_BASAL_TEMPLATE);
    }) && ok;
#endif
}

bool PumpService::subscribeTimeEvents()
{
    bool ok = mDispatcher.subscribe<SetClock>([this](const SetClock &request) { handleSetClock(request); });
    ok = mDispatcher.subscribe<SetTimeZone>([this](const SetTimeZone &request) {
        ServiceCommand cmd{};
        cmd.type = CommandType::SET_TIME_ZONE;
        cmd.payload.timeZone = request.setting;
        enqueueCommand(cmd);
    }) && ok;
    ok = mDispatcher.subscribe<PhoneTimeZoneReport>([this](const PhoneTimeZoneReport &report) {
        ServiceCommand cmd{};
        cmd.type = CommandType::PHONE_TIME_ZONE_REPORT;
        cmd.payload.phoneZone = report.zone;
        enqueueCommand(cmd);
    }) && ok;
    ok = mDispatcher.subscribe<RefusePhoneTimeZone>([this](const RefusePhoneTimeZone &) {
        enqueueCommand(CommandType::REFUSE_PHONE_TIME_ZONE);
    }) && ok;
    ok = mDispatcher.subscribe<SetConfirmPhoneTimeZone>([this](const SetConfirmPhoneTimeZone &request) {
        ServiceCommand cmd{};
        cmd.type = CommandType::SET_CONFIRM_PHONE_TIME_ZONE;
        cmd.payload.confirmPhoneZone = request.confirm;
        enqueueCommand(cmd);
    }) && ok;
    return ok;
}

bool PumpService::syncBasalSchedulerLocked()
{
    const bool synced =
        mBasalScheduler.setProfile(mLedger.getBasalProfile(), mSafetySupervisor.getLimits().maxBasalRateUph);
    if (!synced)
    {
        LOG_ERR("Active ledger profile could not be synchronized to the scheduler; latching storage fault");
        mSafetySupervisor.latchFault(FaultLockoutFlags::STORAGE);
    }
    return synced;
}

void PumpService::syncStateFromLedgerLocked()
{
    mTimeZones.restore(mLedger.getTimeZoneSetting());
    mBasalScheduler.setTimeZone(mTimeZones.setting().zone());
    mSafetySupervisor.setTimeZoneKnown(mTimeZones.setting().isValid());

    (void)mSafetySupervisor.setLimits(mLedger.getSafetyLimits());
    mSafetySupervisor.seedMinValidTimestamp(mLedger.getNewestDeliveryTimestamp());
    (void)syncBasalSchedulerLocked();
    mBasalScheduler.resetAnchor();

    // Also keep a stop that could not be saved
    mSafetySupervisor.setTherapyStopped(mSafetySupervisor.isTherapyStopped() || mLedger.isTherapyStopped());

    const PlungerState &plunger = mLedger.getPlungerState();
    mSafetySupervisor.setReservoirState(plunger.reservoirAttached, plunger.reservoirKnown, plunger.reservoirUnits);
    mSafetySupervisor.setPrimed(plunger.primed);

    const uint8_t persistedFaults = mLedger.getLatchedFaults();
    if (persistedFaults != FaultLockoutFlags::NONE)
    {
        mSafetySupervisor.latchFault(persistedFaults);
    }
}

void PumpService::init()
{
    auto expected = StartupState::NOT_STARTED;
    if (!mStartupState.compare_exchange_strong(expected, StartupState::STARTING))
    {
        LOG_ERR("PumpService startup already attempted");
        return;
    }
    if (k_current_get() == k_work_queue_thread_get(&mWorkQueue))
    {
        abortStartup(-EDEADLK);
        return;
    }
    const int submitRc = k_work_submit_to_queue(&mWorkQueue, &mInitWork.work);
    if (submitRc < 0)
    {
        abortStartup(submitRc);
        return;
    }
    const int waitRc = k_sem_take(&mInitDone, K_SECONDS(STARTUP_TIMEOUT_SEC));
    if (waitRc != 0)
    {
        abortStartup(waitRc);
        return;
    }
    mInitFailed.store(mBootStorageFailed);
    mStartupState.store(mBootStorageFailed ? StartupState::RECOVERY_REQUIRED : StartupState::READY);
    armBasalTick();
}

void PumpService::abortStartup(int error)
{
    mStartupState.store(StartupState::ABORTED);
    mInitFailed.store(true);
    LOG_ERR("PumpService startup aborted (%d)", error);
    const int rc = k_work_submit_to_queue(&mWorkQueue, &mSnapshotWork.work);
    if (rc < 0)
    {
        LOG_ERR("Failed to submit startup fault snapshot (%d)", rc);
    }
}

void PumpService::armBasalTick()
{
    const auto state = mStartupState.load();
    if (state != StartupState::READY && state != StartupState::RECOVERY_REQUIRED)
    {
        return;
    }
    const int rc = k_work_schedule_for_queue(&mWorkQueue, &mBasalWork.work, K_SECONDS(BASAL_TICK_INTERVAL_SEC));
    if (rc < 0)
    {
        abortStartup(rc);
    }
}

void PumpService::handleCommandWork(struct k_work *work)
{
    auto *container = CONTAINER_OF(work, CommandWorkContainer, work);
    container->service->processQueuedCommands();
}

void PumpService::handleInitWork(struct k_work *work)
{
    auto *container = CONTAINER_OF(work, CommandWorkContainer, work);
    container->service->initializeOnWorkQueue();
}

void PumpService::initializeOnWorkQueue()
{
    if (mStartupState.load() != StartupState::STARTING)
    {
        return;
    }
    bool initFailed = false;
    uint8_t persistedFaults = FaultLockoutFlags::NONE;
    {
        utils::lock_guard lock(mMutex);
        const int ledgerRc = mLedger.init();
        mLedgerLoadAttempted = true;
        if (ledgerRc != 0)
        {
            LOG_ERR("DeliveryLedger init failed (%d); latching fault lockout", ledgerRc);
            mSafetySupervisor.latchFault(FaultLockoutFlags::STORAGE);
            initFailed = true;
        }

        syncStateFromLedgerLocked();
        initFailed = initFailed || mSafetySupervisor.hasFault(FaultLockoutFlags::STORAGE);
        mBootTbrClosureDone = false;
        if (!initFailed)
        {
            (void)closeUnclosedTbrOnBootLocked();
            (void)flushBasalHistoryLocked(mClock.now());
        }
        persistedFaults = mLedger.getLatchedFaults();
    }

    if (mStartupState.load() != StartupState::STARTING)
    {
        handleStopTherapySync();
        handlePendingHardwareFaults();
        return;
    }

    if (initFailed)
    {
        emitAnnunciation(AnnunciationType::SYSTEM_ISSUE, false);
    }
    if ((persistedFaults & FaultLockoutFlags::OCCLUSION) != 0U)
    {
        emitAnnunciation(AnnunciationType::OCCLUSION_DETECTED, false);
    }
    if ((persistedFaults & FaultLockoutFlags::HARDWARE) != 0U)
    {
        emitAnnunciation(AnnunciationType::MECHANICAL_ISSUE, false);
    }
    if ((persistedFaults & FaultLockoutFlags::RESERVOIR_EMPTY) != 0U)
    {
        emitAnnunciation(AnnunciationType::RESERVOIR_EMPTY, false);
    }
    if ((persistedFaults & FaultLockoutFlags::MAGNETIC) != 0U)
    {
        emitAnnunciation(AnnunciationType::MAGNETIC_FAULT, false);
    }

    mPumpDevice.init();
    handleStopTherapySync();
    handlePendingHardwareFaults();
    if (mStartupState.load() == StartupState::STARTING)
    {
        mBootStorageFailed = initFailed;
        publishTherapySnapshot();
        k_sem_give(&mInitDone);
    }
}

void PumpService::buildTherapySnapshotLocked(PumpTherapySnapshot &outSnapshot) const
{
    const time_t now = mClock.now();
    const SafetyLimits &limits = mSafetySupervisor.getLimits();
    outSnapshot = PumpTherapySnapshot{};
    outSnapshot.activeMode = mSafetySupervisor.getActiveMode();
    outSnapshot.operationalState = mOperationalState;
    outSnapshot.reservoirAttached = mSafetySupervisor.isReservoirAttached();
    outSnapshot.reservoirLevelKnown = mSafetySupervisor.isReservoirLevelKnown();
    outSnapshot.reservoirLevelUnits = mSafetySupervisor.getReservoirLevelUnits();
    outSnapshot.primed = mSafetySupervisor.isPrimed();
    outSnapshot.calibrated = mSafetySupervisor.isCalibrated();
    outSnapshot.plungerRetracted = mSafetySupervisor.isPlungerRetracted();
    outSnapshot.usbConnected = mSafetySupervisor.isUsbConnected();
    outSnapshot.magneticInterference = mSafetySupervisor.isMagneticInterference();
    const bool unresolvedReconcile =
        mLedger.hasPendingReconciliation() &&
        (outSnapshot.activeMode == PumpActiveMode::IDLE || outSnapshot.activeMode == PumpActiveMode::FAULT_LOCKOUT);
    outSnapshot.deliveryReady =
        mStartupState.load() == StartupState::READY && mSafetySupervisor.isDeliveryReady(now) && !unresolvedReconcile;
    // Stop, not Pause: a paused pump delivers the missed insulin afterwards (IDS 4.2.1.1).
    outSnapshot.therapyControlState = outSnapshot.deliveryReady ? mDeviceTherapyState : TherapyControlState::STOP;
    outSnapshot.clockJumpLatched = mSafetySupervisor.isClockJumpLatched();
    outSnapshot.faultLockout = mSafetySupervisor.isFaulted();
    outSnapshot.faultLockoutMask = mSafetySupervisor.getFaultLockoutMask();
    outSnapshot.scheduledBasalRateUph = mBasalScheduler.getScheduledRateAt(now);
    outSnapshot.effectiveBasalRateUph = effectiveBasalRateLocked(now);
    outSnapshot.therapyStopped = mSafetySupervisor.isTherapyStopped();
    outSnapshot.therapyStopUnsaved = mTherapyStopUnsaved;
    outSnapshot.activeBolus = mActiveBolus;
    outSnapshot.activeBolusId = DeliveryLedger::bolusId(mActiveBolusId.load(std::memory_order_acquire));
    outSnapshot.lastBolusId = mLastBolusId;
    outSnapshot.deliveredLastHourUnits = (now > 0) ? mLedger.getDeliveredWithinWindow(now, 3600) : 0.0f;
    outSnapshot.activeTbr = mBasalScheduler.getTempBasalRate();
    outSnapshot.basalProfile = mLedger.getBasalProfile();
#ifdef CONFIG_IB_SHELL
    outSnapshot.activeBasalTemplate = mNoActiveBasalTemplateForTest ? 0U : mLedger.getBasalTemplates().activeTemplate;
#else
    outSnapshot.activeBasalTemplate = mLedger.getBasalTemplates().activeTemplate;
#endif
    outSnapshot.configuredBasalTemplates = mLedger.getBasalTemplates().configuredMask();
    outSnapshot.basalTemplateRevision = mLedger.getBasalTemplateRevision();
    outSnapshot.safetyLimits = limits;
    outSnapshot.timeZone = mTimeZones.setting();
    outSnapshot.waitingPhoneZone = mTimeZones.waitingPhoneZone();
    outSnapshot.phoneZoneChanges = mPhoneZoneChanges;
    outSnapshot.phoneProfileChanges = mPhoneProfileChanges;
    outSnapshot.today = mLedger.getDailyTotals();
    outSnapshot.delivered = mLedger.getDeliveredTotals();
    outSnapshot.todayValid = mLedger.isDailyTotalValid();
    outSnapshot.deliveredValid = mLedger.isDeliveredTotalValid();
    outSnapshot.nextHistorySequence = mLedger.getNextLogSequence();
    outSnapshot.annunciations = mActiveAnnunciations;
    outSnapshot.timestamp = now;
}

void PumpService::publishTherapySnapshot()
{
    PumpTherapySnapshot snap{};
    bool clockReady = false;
    bool hadClockAlarm = false;
    {
        utils::lock_guard lock(mMutex);
        reconcileAnnunciationsLocked();
        buildTherapySnapshotLocked(snap);
        snap.snapshotSequence = ++mSnapshotSequence;
        clockReady = mSafetySupervisor.isClockReady(snap.timestamp);
        hadClockAlarm = mActiveAnnunciations.hasAnnunciation(AnnunciationType::DATE_TIME_ISSUE);
    }
    if (clockReady && mClockAlarmActive.load(std::memory_order_acquire))
    {
        // A clock that was never set recovers without an acknowledgment, so end its alarm here.
        emitAnnunciation(AnnunciationType::DATE_TIME_ISSUE, true);
        if (hadClockAlarm)
        {
            return;
        }
    }
    mDispatcher.dispatch(snap);
}

PumpService::ClockSyncSideEffects PumpService::syncPumpClockLocked(time_t now)
{
    ClockSyncSideEffects effects{};
    if (now <= 0)
    {
        return effects;
    }

    const bool hadClock = mSafetySupervisor.hasSeenClock();
    const ClockSyncResult sync = mSafetySupervisor.syncClock(now);
    mLedger.setClockTrusted(mSafetySupervisor.isTimeValid(now));
    if (!hadClock && mSafetySupervisor.hasSeenClock() && !mReferenceTimeLogged)
    {
        mReferenceTimeLogged = true;
        (void)mLedger.appendLog(LedgerEventType::REFERENCE_TIME, 0.0f, ReferenceTimeCode::CLOCK_SET, now);
    }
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
            logTbrEndedLocked(true, now);
        }
        mBasalScheduler.resetAnchor();
    }
    return effects;
}

void PumpService::logEffectiveBasalRateIfChangedLocked(time_t now)
{
    if (now <= 0)
    {
        return;
    }
    const float effectiveRate = effectiveBasalRateLocked(now);
    if (!mLastLoggedBasalRateUph.has_value() || std::fabs(effectiveRate - *mLastLoggedBasalRateUph) > 1e-4f)
    {
        const uint16_t oldRate = static_cast<uint16_t>(history_detail::toMilli(mLastLoggedBasalRateUph.value_or(0.0f)));
        mLastLoggedBasalRateUph = effectiveRate;
        (void)mLedger.appendLog(LedgerEventType::BASAL_RATE_CHANGED, effectiveRate, 0U, now,
                                history_detail::pack(oldRate));
    }
}

bool PumpService::flushBasalHistoryLocked(time_t now, uint8_t mask)
{
    if ((mLedger.pendingBasalHistoryMask() & mask) == 0U)
    {
        return true;
    }
    if (now < SafetySupervisor::MIN_PLAUSIBLE_EPOCH)
    {
        return false;
    }
    const int rc = mLedger.flushBasalTemplateHistory(now);
    if (rc != 0 && rc != -EAGAIN)
    {
        LOG_ERR("Basal profile history still pending (%d)", rc);
    }
    return (mLedger.pendingBasalHistoryMask() & mask) == 0U;
}

void PumpService::logTbrStartedLocked(const TempBasalRequest &request, time_t now)
{
    const auto oldRate = static_cast<uint16_t>(history_detail::toMilli(mLastLoggedBasalRateUph.value_or(0.0f)));
    const int64_t uptime = mClock.uptimeSeconds();
    LoggedTbr tbr{request.rateUph, uptime, uptime, uptime + request.durationMinutes * int64_t{SEC_PER_MIN}};
    if (mLoggedTbr.has_value())
    {
        const auto elapsedMinutes = static_cast<uint16_t>((uptime - mLoggedTbr->changeUptimeSec) / SEC_PER_MIN);
        tbr.startUptimeSec = mLoggedTbr->startUptimeSec;
        (void)mLedger.appendLog(LedgerEventType::TBR_CHANGED, request.rateUph, request.durationMinutes, now,
                                history_detail::pack(oldRate, elapsedMinutes));
    }
    else
    {
        (void)mLedger.appendLog(LedgerEventType::TBR_STARTED, request.rateUph, request.durationMinutes, now,
                                history_detail::pack(oldRate));
    }
    mLoggedTbr = tbr;
    mLastLoggedBasalRateUph = request.rateUph; // The entry includes the change of the basal rate
}

void PumpService::logTbrEndedLocked(bool canceled, time_t now)
{
    if (!mLoggedTbr.has_value())
    {
        return;
    }
    const int64_t endUptime = std::min(mClock.uptimeSeconds(), mLoggedTbr->endUptimeSec); // Noticed at a basal tick
    const int64_t minutes = std::min<int64_t>((endUptime - mLoggedTbr->startUptimeSec) / SEC_PER_MIN, UINT16_MAX);
    const float newRate = effectiveBasalRateLocked(now);
    (void)mLedger.appendLog(
        LedgerEventType::TBR_ENDED, mLoggedTbr->rateUph, canceled ? TbrEndCode::CANCELED : TbrEndCode::COMPLETED,
        (now > 0) ? now : 0,
        history_detail::pack(static_cast<uint16_t>(history_detail::toMilli(newRate)), static_cast<uint16_t>(minutes)));
    mLoggedTbr.reset();
    mLastLoggedBasalRateUph = newRate; // The entry includes the change of the basal rate
}

bool PumpService::beginDeliveryLocked(DeliveryKind kind, float units, time_t now, const StartConditions &conditions,
                                      bool &canceledBeforeStart, SafetyDecision &decision)
{
    if (mClock.uptimeSeconds() > conditions.latestUptimeSec)
    {
        decision = SafetyDecision{false, SafetyRejectReason::REQUEST_TOO_OLD, AnnunciationType::BOLUS_CANCELED};
        return false;
    }
    const float startReservoir = mSafetySupervisor.getReservoirLevelUnits();
    const int ledgerRc = mLedger.beginDelivery(kind, units, startReservoir, now, conditions.activationType);
    if (ledgerRc != 0)
    {
        LOG_ERR("Failed to persist in-flight delivery (%d); blocking actuation", ledgerRc);
        decision = SafetyDecision{false, SafetyRejectReason::STORAGE_ERROR, AnnunciationType::SYSTEM_ISSUE};
        return false;
    }
    if (kind == DeliveryKind::BOLUS)
    {
        const uint16_t bolusIdCode = DeliveryLedger::bolusId(mLedger.getInFlightDelivery().deliveryId);
        (void)mLedger.appendLog(LedgerEventType::BOLUS_PROGRAMMED, units, bolusIdCode, now,
                                history_detail::pack(static_cast<uint16_t>(conditions.activationType)));
    }
    if (mStopGeneration.load(std::memory_order_acquire) != conditions.stopGeneration)
    {
        (void)mLedger.commitDelivery(0.0f, startReservoir, true, now);
        canceledBeforeStart = true;
        return false;
    }
    if (mClock.uptimeSeconds() > conditions.latestUptimeSec)
    {
        // After the flash writes above, because those are the most likely to be slow
        (void)mLedger.commitDelivery(0.0f, startReservoir, true, now);
        decision = SafetyDecision{false, SafetyRejectReason::REQUEST_TOO_OLD, AnnunciationType::BOLUS_CANCELED};
        return false;
    }
    const PumpActiveMode mode =
        (kind == DeliveryKind::BOLUS) ? PumpActiveMode::DELIVERING_BOLUS : PumpActiveMode::DELIVERING_BASAL;
    if (kind == DeliveryKind::BOLUS)
    {
        mLastBolusId = DeliveryLedger::bolusId(mLedger.getInFlightDelivery().deliveryId);
    }
    mSafetySupervisor.setActiveMode(mode);
    mSafetySupervisor.setPlungerRetracted(false);
    mInFlightStartStopGeneration = conditions.stopGeneration;
    mActiveBolusId.store((kind == DeliveryKind::BOLUS) ? mLedger.getInFlightDelivery().deliveryId : 0U,
                         std::memory_order_release);
    mDeliveryOrPrimeActive.store(true, std::memory_order_release);
    return true;
}

void PumpService::logRejectionAlarmLocked(const SafetyDecision &decision, float value, time_t now)
{
    (void)decision;
    (void)value;
    (void)now;
}

void PumpService::dispatchClockSyncEvents(const ClockSyncSideEffects &clockSync, bool dispatchJump)
{
    if (clockSync.tbrCanceled)
    {
        emitAnnunciation(AnnunciationType::TBR_OVER, false);
    }
    if (dispatchJump && clockSync.jumpLatched)
    {
        emitAnnunciation(AnnunciationType::DATE_TIME_ISSUE, false);
    }
}

void PumpService::startDeviceBolus(float units, time_t timestamp, uint32_t deliveryId, uint32_t stopGeneration)
{
    if (mCanceledBolusId.load(std::memory_order_acquire) == deliveryId ||
        mStopGeneration.load(std::memory_order_acquire) != stopGeneration)
    {
        // Never reached the device, so close it here
        BolusProgressUpdate canceled{};
        canceled.requestedAmount = units;
        canceled.requestedTimestamp = timestamp;
        canceled.completed = true;
        bolusProgressUpdate(canceled);
        return;
    }

    mPumpDevice.onBolusRequest(units, timestamp, deliveryId);
    if (mCanceledBolusId.load(std::memory_order_acquire) == deliveryId)
    {
        mPumpDevice.onCancelDelivery(deliveryId); // Cancelled while the device started
    }
    if (mStopGeneration.load(std::memory_order_acquire) != stopGeneration)
    {
        mPumpDevice.onStopBolusRequest();
    }
}

void PumpService::emitAnnunciation(AnnunciationType type, bool cancel)
{
    // PumpService's PumpAnnunciationStatus subscriber drives mAlarmAudio once for every
    // annunciation source (PumpService, PowerService, etc.).
    mDispatcher.dispatch(PumpAnnunciationStatus{type, cancel});
}

int PumpService::closeUnclosedTbrOnBootLocked()
{
    if (mBootTbrClosureDone)
    {
        return 0;
    }
    if (!mLedger.ensureLogComplete())
    {
        return -EIO;
    }
    const auto openTbr = mLedger.latestUnclosedTbr();
    if (!openTbr.has_value())
    {
        mBootTbrClosureDone = true;
        return 0;
    }
    const time_t now = mClock.now();
    const float scheduledRate = effectiveBasalRateLocked(now);
    const int rc =
        mLedger.appendLog(LedgerEventType::TBR_ENDED, openTbr->units, TbrEndCode::ERROR_ABORT,
                          (now > 0) ? now : static_cast<time_t>(openTbr->timestamp),
                          history_detail::pack(static_cast<uint16_t>(history_detail::toMilli(scheduledRate)), 0U));
    if (rc == 0)
    {
        mBootTbrClosureDone = true;
    }
    else
    {
        LOG_ERR("Failed closing orphaned TBR on boot (%d)", rc);
    }
    return rc;
}

int PumpService::appendAnnunciationLogLocked(LedgerEventType type, float units, AnnunciationType annunciation,
                                             time_t now, uint16_t state)
{
    const auto seq = mActiveAnnunciations.sequenceOf(annunciation);
    if (!mAnnunciationIdBaseReady && state != AnnunciationEventState::AUDIT)
    {
        if (seq.has_value() && mPendingAnnunciationLogCount < mPendingAnnunciationLogs.size())
        {
            mPendingAnnunciationLogs[mPendingAnnunciationLogCount] =
                PendingAnnunciationLog{type, annunciation, *seq, state, now};
            ++mPendingAnnunciationLogCount;
        }
        return 0;
    }
    const uint16_t instanceId = seq.has_value() ? static_cast<uint16_t>(mFirstAnnunciationId + *seq) : 0U;
    return mLedger.appendLog(type, units, static_cast<uint16_t>(annunciation), now,
                             history_detail::pack(instanceId, state));
}

void PumpService::handleAnnunciationAudio(const PumpAnnunciationStatus &status)
{
    AlarmAudioAction action{};
    bool listChanged = false;
    {
        utils::lock_guard lock(mMutex);
        if (status.cancel)
        {
            const bool stillLatched = (status.annunciation == AnnunciationType::OCCLUSION_DETECTED &&
                                       mSafetySupervisor.hasFault(FaultLockoutFlags::OCCLUSION)) ||
                                      (status.annunciation == AnnunciationType::MECHANICAL_ISSUE &&
                                       mSafetySupervisor.hasFault(FaultLockoutFlags::HARDWARE)) ||
                                      (status.annunciation == AnnunciationType::RESERVOIR_EMPTY &&
                                       mSafetySupervisor.hasFault(FaultLockoutFlags::RESERVOIR_EMPTY)) ||
                                      (status.annunciation == AnnunciationType::MAGNETIC_FAULT &&
                                       mSafetySupervisor.hasFault(FaultLockoutFlags::MAGNETIC)) ||
                                      (status.annunciation == AnnunciationType::SYSTEM_ISSUE &&
                                       mSafetySupervisor.hasFault(FaultLockoutFlags::STORAGE));
            if (stillLatched)
            {
                return;
            }
        }
        const int64_t nowUptime = mClock.uptimeSeconds();
        if (status.annunciation == AnnunciationType::DATE_TIME_ISSUE)
        {
            if (status.cancel)
            {
                mClockAlarmActive.store(false, std::memory_order_release);
            }
            else if (!mSafetySupervisor.isClockReady(mClock.now()))
            {
                mClockAlarmActive.store(true, std::memory_order_release);
            }
        }
        action = status.cancel ? mAlarmAudio.onAlarmCleared(status.annunciation, nowUptime)
                               : mAlarmAudio.onAlarmRaised(status.annunciation, nowUptime);
        const bool usbOnly = mSafetySupervisor.isUsbConnected() && !mSafetySupervisor.isFaulted();
        listChanged = mActiveAnnunciations.updateAnnunciation(status.annunciation, status.cancel, usbOnly);
        if (listChanged && !status.cancel)
        {
            const bool isFault = (status.annunciation == AnnunciationType::OCCLUSION_DETECTED ||
                                  status.annunciation == AnnunciationType::MECHANICAL_ISSUE ||
                                  status.annunciation == AnnunciationType::RESERVOIR_EMPTY ||
                                  status.annunciation == AnnunciationType::MAGNETIC_FAULT);
            const time_t now = mClock.now();
            (void)appendAnnunciationLogLocked(isFault ? LedgerEventType::FAULT : LedgerEventType::ALARM, 0.0f,
                                              status.annunciation, (now > 0) ? now : 0,
                                              AnnunciationEventState::PENDING);
        }
        if (status.cancel)
        {
            clearSnoozeForLocked(status.annunciation);
        }
        syncAnnunciationSeqMirrorLocked();
    }
    executeAudioAction(action);
    if (listChanged)
    {
        publishTherapySnapshot();
    }
}

void PumpService::syncAnnunciationSeqMirrorLocked()
{
    utils::lock_guard lock(mAnnunciationSeqMutex);
    mAnnunciationSeqMirrorCount = mActiveAnnunciations.activeAnnunciationCount;
    for (uint8_t i = 0U; i < mAnnunciationSeqMirrorCount; ++i)
    {
        mAnnunciationSeqMirror[i] = AnnunciationSeqEntry{mActiveAnnunciations.activeAnnunciations[i],
                                                         mActiveAnnunciations.annunciationSequence[i]};
    }
}

std::optional<uint16_t> PumpService::lookupAnnunciationSequence(AnnunciationType type)
{
    utils::lock_guard lock(mAnnunciationSeqMutex);
    for (uint8_t i = 0U; i < mAnnunciationSeqMirrorCount; ++i)
    {
        if (mAnnunciationSeqMirror[i].type == type)
        {
            return mAnnunciationSeqMirror[i].sequence;
        }
    }
    return std::nullopt;
}

void PumpService::reconcileAnnunciationsLocked()
{
    AnnunciationReconcileState state{};
    state.faultLockout = mSafetySupervisor.isFaulted();
    state.faultLockoutMask = mSafetySupervisor.getFaultLockoutMask();
    state.usbConnected = mSafetySupervisor.isUsbConnected();
    state.therapyStopUnsaved = mTherapyStopUnsaved;
    state.reservoirAttached = mSafetySupervisor.isReservoirAttached();
    state.reservoirLevelKnown = mSafetySupervisor.isReservoirLevelKnown();
    state.reservoirLevelUnits = mSafetySupervisor.getReservoirLevelUnits();
    state.primed = mSafetySupervisor.isPrimed();
    mActiveAnnunciations.reconcilePumpState(state);
    syncAnnunciationSeqMirrorLocked();

    for (AnnunciationSnooze &snooze : mAnnunciationSnoozes)
    {
        if (snooze.untilSec == 0)
        {
            continue;
        }
        bool stillActive = false;
        for (uint8_t i = 0U; i < mActiveAnnunciations.activeAnnunciationCount; ++i)
        {
            if (mActiveAnnunciations.annunciationSequence[i] == snooze.sequence &&
                !mActiveAnnunciations.annunciationAcknowledged[i])
            {
                stillActive = true;
                break;
            }
        }
        if (!stillActive)
        {
            snooze = {};
        }
    }
}

void PumpService::clearSnoozeForLocked(AnnunciationType type)
{
    for (uint8_t i = 0U; i < mActiveAnnunciations.activeAnnunciationCount; ++i)
    {
        if (mActiveAnnunciations.activeAnnunciations[i] == type)
        {
            const uint16_t seq = mActiveAnnunciations.annunciationSequence[i];
            for (AnnunciationSnooze &snooze : mAnnunciationSnoozes)
            {
                if (snooze.untilSec != 0 && snooze.sequence == seq)
                {
                    snooze = {};
                }
            }
            mActiveAnnunciations.annunciationSnoozed[i] = false;
            return;
        }
    }
    // Also prune any snooze whose annunciation was already removed.
    reconcileAnnunciationsLocked();
}

bool PumpService::snoozeAnnunciationLocked(AnnunciationType type, int64_t nowUptimeSec)
{
    for (uint8_t i = 0U; i < mActiveAnnunciations.activeAnnunciationCount; ++i)
    {
        if (mActiveAnnunciations.activeAnnunciations[i] != type || mActiveAnnunciations.annunciationAcknowledged[i])
        {
            continue;
        }
        const uint16_t sequence = mActiveAnnunciations.annunciationSequence[i];
        AnnunciationSnooze *slot = &mAnnunciationSnoozes[0];
        for (AnnunciationSnooze &snooze : mAnnunciationSnoozes)
        {
            if (snooze.untilSec != 0 && snooze.sequence == sequence)
            {
                return false; // Already snoozed; do not extend.
            }
            slot = (snooze.untilSec < slot->untilSec) ? &snooze : slot;
        }
        *slot = AnnunciationSnooze{sequence, nowUptimeSec + annunciation_policy::SNOOZE_SEC};
        mActiveAnnunciations.annunciationSnoozed[i] = true;
        return true;
    }
    return false;
}

bool PumpService::expireAnnunciationSnoozesLocked(int64_t nowUptimeSec)
{
    bool expired = false;
    for (AnnunciationSnooze &snooze : mAnnunciationSnoozes)
    {
        if (snooze.untilSec == 0 || nowUptimeSec < snooze.untilSec)
        {
            continue;
        }
        for (uint8_t i = 0U; i < mActiveAnnunciations.activeAnnunciationCount; ++i)
        {
            if (mActiveAnnunciations.annunciationSequence[i] == snooze.sequence &&
                mActiveAnnunciations.annunciationSnoozed[i])
            {
                mActiveAnnunciations.annunciationSnoozed[i] = false;
                expired = true;
            }
        }
        snooze = {};
    }
    return expired;
}

bool PumpService::hasAnyActiveSnoozeLocked() const
{
    for (const AnnunciationSnooze &snooze : mAnnunciationSnoozes)
    {
        if (snooze.untilSec != 0)
        {
            return true;
        }
    }
    return false;
}

void PumpService::syncPendingSafetyStateLocked()
{
    const uint8_t pending = mPendingHardwareFaultMask.load(std::memory_order_acquire);
    if (pending != FaultLockoutFlags::NONE)
    {
        mSafetySupervisor.latchFault(pending);
    }
    if (mStopTherapyPending.load(std::memory_order_acquire))
    {
        applyTherapyStopLocked();
    }
}

bool PumpService::hasAnySystemIssueCauseLocked() const
{
    return mSafetySupervisor.hasFault(FaultLockoutFlags::STORAGE) || mUsbSystemIssueActive ||
           mReconcileSystemIssueActive || mTherapyStopUnsaved;
}

void PumpService::executeAudioAction(const AlarmAudioAction &action)
{
    if (action.stopTone)
    {
        mPumpDevice.stopAudioTone();
    }
    else if (action.playTone != AudioTone::NONE)
    {
        mPumpDevice.playAudioTone(action.playTone);
    }

    utils::lock_guard lock(mMutex);
    const bool keepAudioTickerRunning = mAlarmAudio.needsPeriodicTick() || hasAnyActiveSnoozeLocked();
    if (keepAudioTickerRunning)
    {
        (void)k_work_schedule_for_queue(&mWorkQueue, &mAudioWork.work, K_SECONDS(AUDIO_TICK_INTERVAL_SEC));
    }
    else
    {
        (void)k_work_cancel_delayable(&mAudioWork.work);
    }
}

void PumpService::emitRejection(const SafetyDecision &decision, float requestedUnits)
{
    if (decision.reason == SafetyRejectReason::USB_WEAR_INTERLOCK)
    {
        utils::lock_guard lock(mMutex);
        mUsbSystemIssueActive = true;
    }
    mDispatcher.dispatch(SafetyRejectionEvent{decision.reason, requestedUnits});
    if (decision.annunciation.has_value())
    {
        emitAnnunciation(*decision.annunciation, false);
    }
}

void PumpService::handleBolusRequest(const BolusRequest &request, const StartConditions &conditions)
{
    LOG_DBG("Bolus request received: %.2f", static_cast<double>(request.amount));
    SafetyDecision decision{};
    ClockSyncSideEffects clockSync{};
    bool shouldDeliver = false;
    bool canceledBeforeStart = false;
    uint32_t deliveryId = 0U;
    {
        utils::lock_guard lock(mMutex);
        syncPendingSafetyStateLocked();
        mSafetySupervisor.setUsbConnected(mUsbConnected.load(std::memory_order_acquire));
        if (mStopGeneration.load(std::memory_order_acquire) != conditions.stopGeneration)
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
                shouldDeliver = beginDeliveryLocked(DeliveryKind::BOLUS, request.amount, now, conditions,
                                                    canceledBeforeStart, decision);
                deliveryId = mLedger.getInFlightDelivery().deliveryId;
                mActiveBolus = ActiveBolus{request.amount, request.request.source, request.activationType};
            }
            else
            {
                logRejectionAlarmLocked(decision, request.amount, now);
            }
        }
    }

    dispatchClockSyncEvents(clockSync, false);
    if (clockSync.jumpLatched || clockSync.tbrCanceled)
    {
        publishTherapySnapshot();
    }

    if (canceledBeforeStart)
    {
        LOG_INF("Dropping queued bolus superseded by StopBolus");
        emitAnnunciation(AnnunciationType::BOLUS_CANCELED, false);
        answer(request.request, RequestKind::BOLUS, refuse(SafetyRejectReason::CANCELED));
        return;
    }

    if (!shouldDeliver)
    {
        LOG_WRN("Bolus rejected by SafetySupervisor (reason=%u)", static_cast<unsigned>(decision.reason));
        emitRejection(decision, request.amount);
        answer(request.request, RequestKind::BOLUS, decision);
        return;
    }

    // Before the first progress update, so the sender knows which bolus that is about
    answer(request.request, RequestKind::BOLUS, decision, DeliveryLedger::bolusId(deliveryId));
    startDeviceBolus(request.amount, request.timestamp, deliveryId, conditions.stopGeneration);
    publishTherapySnapshot();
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

void PumpService::answer(const RequestId &request, RequestKind kind, const SafetyDecision &decision, uint16_t bolusId)
{
    LOG_INF("Request %u answered: %s (kind=%u reason=%u bolus=%u)", static_cast<unsigned>(request.number),
            decision.allowed ? "accepted" : "refused", static_cast<unsigned>(kind),
            static_cast<unsigned>(decision.reason), static_cast<unsigned>(bolusId));
    mDispatcher.dispatch(RequestAnswer{request, kind, decision.allowed, decision.reason, bolusId});
}

void PumpService::refuseCommand(const ServiceCommand &cmd, SafetyRejectReason reason)
{
    const SafetyDecision refused = refuse(reason);
    switch (cmd.type)
    {
    case CommandType::BOLUS_REQUEST:
        answer(cmd.payload.bolus.request, RequestKind::BOLUS, refused);
        break;
    case CommandType::TEMP_BASAL_REQUEST:
        answer(cmd.payload.tempBasal.request, RequestKind::TEMP_BASAL, refused);
        break;
    case CommandType::CANCEL_TEMP_BASAL:
        answer(cmd.payload.request, RequestKind::CANCEL_TEMP_BASAL, refused);
        break;
    case CommandType::RESUME_THERAPY:
        answer(cmd.payload.request, RequestKind::RESUME_THERAPY, refused);
        break;
    case CommandType::BASAL_PROFILE_UPDATE:
        answer(cmd.payload.basalProfile.request, RequestKind::BASAL_PROFILE, refused);
        break;
    case CommandType::BASAL_TEMPLATE_ACTIVATE:
        answer(cmd.payload.basalTemplateActivate.request, RequestKind::BASAL_TEMPLATE_ACTIVATE, refused);
        break;
    case CommandType::BASAL_TEMPLATE_RESET:
        answer(cmd.payload.basalTemplateReset.request, RequestKind::BASAL_TEMPLATE_RESET, refused);
        break;
    case CommandType::BASAL_TEMPLATE_READ:
        mDispatcher.dispatch(BasalTemplateView{cmd.payload.basalTemplateRead.request,
                                               cmd.payload.basalTemplateRead.templateNumber, false, reason});
        break;
    case CommandType::ALARM_ACK:
        answer(cmd.payload.alarmAck.request, RequestKind::ALARM_ACK, refused);
        break;
    case CommandType::ALARM_SNOOZE:
        answer(cmd.payload.alarmSnooze.request, RequestKind::ALARM_SNOOZE, refused);
        break;
    default:
        break;
    }
}

void PumpService::handleCancelBolus(const CancelBolus &request)
{
    // Lock-free like StopBolus, so it never waits for flash writes
    const uint32_t deliveryId = mActiveBolusId.load(std::memory_order_acquire);
    const bool isRunning = deliveryId != 0U && DeliveryLedger::bolusId(deliveryId) == request.bolusId;
    if (isRunning)
    {
        mCanceledBolusId.store(deliveryId, std::memory_order_release);
        mPumpDevice.onCancelDelivery(deliveryId);
    }
    answer(request.request, RequestKind::CANCEL_BOLUS,
           isRunning ? ACCEPTED : refuse(SafetyRejectReason::UNKNOWN_BOLUS_ID), request.bolusId);
}

void PumpService::handleStopTherapy(const StopTherapy &request)
{
    LOG_INF("Therapy stop requested");
    // Before the generation changes: a delivery that is evaluated from now on must see the stop
    mStopTherapyPending.store(true, std::memory_order_release);
    mStopGeneration.fetch_add(1U, std::memory_order_acq_rel);
    if (mDeliveryOrPrimeActive.load(std::memory_order_acquire))
    {
        mPumpDevice.onStopBolusRequest();
    }
    const int rc = k_work_submit_to_queue(&mWorkQueue, &mStopTherapyWork.work);
    if (rc < 0)
    {
        LOG_ERR("Failed to submit therapy stop work: %d", rc);
    }
    answer(request.request, RequestKind::STOP_THERAPY, ACCEPTED);
}

void PumpService::handleStopTherapySync()
{
    if (!mLedgerLoadAttempted)
    {
        return;
    }
    bool tbrCanceled = false;
    {
        utils::lock_guard lock(mMutex);
        if (!mStopTherapyPending.exchange(false, std::memory_order_acq_rel))
        {
            return;
        }
        const time_t now = mClock.now();
        applyTherapyStopLocked();
        tbrCanceled = cancelTbrLocked(now);
        mBasalScheduler.resetAnchor();
        mLastStopReminderUptimeSec = mClock.uptimeSeconds();
        if (mTherapyStopUnlogged)
        {
            mTherapyStopUnlogged = false;
            (void)mLedger.appendLog(LedgerEventType::THERAPY_STATE_CHANGED, 0.0f, TherapyStateCode::STOPPED,
                                    (now > 0) ? now : 0);
            logEffectiveBasalRateIfChangedLocked(now);
        }
    }
    if (tbrCanceled)
    {
        emitAnnunciation(AnnunciationType::TBR_CANCELED, false);
    }
    updateUnsavedStopAlarm();
    publishTherapySnapshot();
}

void PumpService::applyTherapyStopLocked()
{
    // Before all other writes, so a power cut cannot lose the stop
    mSafetySupervisor.setTherapyStopped(true);
    mTherapyStopUnsaved = !mLedger.isTherapyStopSaved();
    mTherapyStopUnlogged = mTherapyStopUnlogged || mTherapyStopUnsaved;
    saveTherapyStopLocked();
}

void PumpService::saveTherapyStopLocked()
{
    if (!mTherapyStopUnsaved)
    {
        return;
    }
    mTherapyStopUnsaved = mLedger.saveTherapyStopped(true) != 0;
    if (mTherapyStopUnsaved)
    {
        LOG_ERR("Therapy is stopped, but this could not be saved. Trying again");
    }
}

void PumpService::updateUnsavedStopAlarm()
{
    bool raise = false;
    bool clear = false;
    {
        utils::lock_guard lock(mMutex);
        const bool isTracking = mAlarmAudio.isTracking(AnnunciationType::SYSTEM_ISSUE);
        raise = mTherapyStopUnsaved && !isTracking;
        clear = mUnsavedStopAlarm && !hasAnySystemIssueCauseLocked() && isTracking;
        mUnsavedStopAlarm = mTherapyStopUnsaved;
    }
    if (raise || clear)
    {
        emitAnnunciation(AnnunciationType::SYSTEM_ISSUE, clear);
    }
}

void PumpService::handleResumeTherapy(const RequestId &request, const StartConditions &conditions)
{
    handleStopTherapySync(); // A stop just before this may not be handled yet
    SafetyDecision decision = ACCEPTED;
    ClockSyncSideEffects clockSync{};
    {
        utils::lock_guard lock(mMutex);
        syncPendingSafetyStateLocked();
        mSafetySupervisor.setUsbConnected(mUsbConnected.load(std::memory_order_acquire));
        const time_t now = mClock.now();
        if (request.source == RequestSource::PHONE)
        {
            // The phone must not show a running therapy while something else still blocks it
            clockSync = syncPumpClockLocked(now);
            decision = mSafetySupervisor.evaluateResume(now);
        }
#ifdef CONFIG_IB_SHELL
        if (decision.allowed && mNoActiveBasalTemplateForTest)
        {
            decision = refuse(SafetyRejectReason::INVALID_INPUT);
        }
#endif
        if (mStopGeneration.load(std::memory_order_acquire) != conditions.stopGeneration)
        {
            decision = refuse(SafetyRejectReason::CANCELED); // The user pressed stop after this
        }
        else if (request.source == RequestSource::PHONE && mClock.uptimeSeconds() > conditions.latestUptimeSec)
        {
            // Again, because saving the stop above can be slow and the phone may have given up by now
            decision = refuse(SafetyRejectReason::REQUEST_TOO_OLD);
        }
        else if (decision.allowed && mSafetySupervisor.isTherapyStopped())
        {
            if (mLedger.saveTherapyStopped(false) != 0)
            {
                decision = refuse(SafetyRejectReason::STORAGE_ERROR);
            }
            else
            {
                mTherapyStopUnsaved = false;
                mSafetySupervisor.setTherapyStopped(false);
                mBasalScheduler.resetAnchor(); // No insulin for the time that the therapy was stopped
                (void)mLedger.appendLog(LedgerEventType::THERAPY_STATE_CHANGED, 0.0f, TherapyStateCode::RESUMED,
                                        (now > 0) ? now : 0);
                logEffectiveBasalRateIfChangedLocked(now);
            }
        }
    }
    dispatchClockSyncEvents(clockSync, false);
    updateUnsavedStopAlarm();
    if (decision.reason == SafetyRejectReason::STORAGE_ERROR)
    {
        emitRejection(decision, 0.0f);
    }
    publishTherapySnapshot();
    answer(request, RequestKind::RESUME_THERAPY, decision);
}

BasalTickResult PumpService::tickSchedulerLocked(time_t now)
{
    const int64_t nowUptime = mClock.uptimeSeconds();
    BasalTickResult result{};
    if (mSafetySupervisor.isTherapyStopped())
    {
        mBasalScheduler.resetAnchor();
    }
    else
    {
        const SafetyLimits &limits = mSafetySupervisor.getLimits();
        result = mBasalScheduler.tick(now, limits.maxBasalRateUph, elapsedSinceBasalLocked(nowUptime),
                                      limits.maxSingleBolusUnits);
    }
    if (now > 0)
    {
        mLastBasalUptimeSec = nowUptime;
    }
    return result;
}

float PumpService::effectiveBasalRateLocked(time_t now) const
{
    return mSafetySupervisor.isTherapyStopped()
               ? 0.0f
               : mBasalScheduler.getEffectiveRateAt(now, mSafetySupervisor.getLimits().maxBasalRateUph);
}

bool PumpService::isStopReminderDueLocked()
{
    const int64_t uptime = mClock.uptimeSeconds();
    if (!mSafetySupervisor.isTherapyStopped() || mLastStopReminderUptimeSec < 0)
    {
        mLastStopReminderUptimeSec = uptime;
        return false;
    }
    if (uptime - mLastStopReminderUptimeSec < STOP_REMINDER_INTERVAL_SEC)
    {
        return false;
    }
    mLastStopReminderUptimeSec = uptime;
    return !mAlarmAudio.hasSoundingCriticalAlarm(); // That one is louder and more important
}

void PumpService::handleRetractRequest(uint32_t stopGeneration)
{
    LOG_DBG("Retract request received");
    SafetyDecision decision{};
    bool emitReconcileAlert = false;
    bool canceledBeforeStart = false;
    {
        utils::lock_guard lock(mMutex);
        syncPendingSafetyStateLocked();
        if (mStopGeneration.load(std::memory_order_acquire) != stopGeneration)
        {
            canceledBeforeStart = true;
        }
        else
        {
            decision = mSafetySupervisor.evaluateRetract();
            if (decision.allowed && mLedger.hasPendingReconciliation())
            {
                if (mSafetySupervisor.isCalibrated())
                {
                    decision = SafetyDecision{false, SafetyRejectReason::PUMP_BUSY, AnnunciationType::SYSTEM_ISSUE};
                }
                else
                {
                    mLedger.setClockTrusted(mSafetySupervisor.isTimeValid(mClock.now()));
                    const ReconciliationResult rec = mLedger.reconcileConservativelyWithoutMeasurement(mClock.now());
                    if (mLedger.hasPendingReconciliation())
                    {
                        decision =
                            SafetyDecision{false, SafetyRejectReason::STORAGE_ERROR, AnnunciationType::SYSTEM_ISSUE};
                    }
                    else if (rec.hadInFlight && !rec.alreadyCommitted)
                    {
                        LOG_WRN("Conservatively reconciled interrupted delivery before uncalibrated retract: %.2f U / "
                                "%.2f U",
                                static_cast<double>(rec.reconciledUnits), static_cast<double>(rec.requestedUnits));
                        mReconcileSystemIssueActive = true;
                        emitReconcileAlert = true;
                    }
                }
            }
            if (decision.allowed)
            {
                mSafetySupervisor.setActiveMode(PumpActiveMode::RETRACTING);
                mSafetySupervisor.setPrimed(false);
                mSafetySupervisor.setPlungerRetracted(false);
                syncPlungerStateToLedger();
                (void)mLedger.appendLog(LedgerEventType::RETRACT, 0.0f, 0U, mClock.now());
            }
        }
    }

    if (canceledBeforeStart)
    {
        LOG_INF("Dropping queued retract superseded by StopBolus");
        return;
    }

    if (emitReconcileAlert)
    {
        emitAnnunciation(AnnunciationType::SYSTEM_ISSUE, false);
    }

    if (!decision.allowed)
    {
        emitRejection(decision, 0.0f);
        return;
    }

    publishTherapySnapshot();
    mPumpDevice.onRetractRequest();
    if (mStopGeneration.load(std::memory_order_acquire) != stopGeneration)
    {
        mPumpDevice.onStopBolusRequest();
    }
}

void PumpService::handlePrimeRequest(uint32_t stopGeneration)
{
    LOG_DBG("Prime request received");
    SafetyDecision decision{};
    bool canceledBeforeStart = false;
    {
        utils::lock_guard lock(mMutex);
        syncPendingSafetyStateLocked();
        mSafetySupervisor.setUsbConnected(mUsbConnected.load(std::memory_order_acquire));
        if (mStopGeneration.load(std::memory_order_acquire) != stopGeneration)
        {
            canceledBeforeStart = true;
        }
        else
        {
            decision = mSafetySupervisor.evaluatePrime();
            if (decision.allowed && mLedger.hasPendingReconciliation())
            {
                decision = SafetyDecision{false, SafetyRejectReason::PUMP_BUSY, AnnunciationType::SYSTEM_ISSUE};
            }
            if (decision.allowed)
            {
                mPrimeStartReservoirUnits = mSafetySupervisor.getReservoirLevelUnits();
                mSafetySupervisor.setActiveMode(PumpActiveMode::PRIMING);
                mSafetySupervisor.setPlungerRetracted(false);
                mDeliveryOrPrimeActive.store(true, std::memory_order_release);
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
    publishTherapySnapshot();
    if (mStopGeneration.load(std::memory_order_acquire) != stopGeneration)
    {
        mPumpDevice.onStopBolusRequest();
    }
}

void PumpService::handleCalibrateRequest(uint32_t stopGeneration)
{
    LOG_INF("Calibrate request received");
    SafetyDecision decision{};
    bool canceledBeforeStart = false;
    {
        utils::lock_guard lock(mMutex);
        syncPendingSafetyStateLocked();
        mSafetySupervisor.setUsbConnected(mUsbConnected.load(std::memory_order_acquire));
        if (mStopGeneration.load(std::memory_order_acquire) != stopGeneration)
        {
            canceledBeforeStart = true;
        }
        else
        {
            decision = mSafetySupervisor.evaluateCalibrate();
            if (decision.allowed && mLedger.hasPendingReconciliation())
            {
                decision = SafetyDecision{false, SafetyRejectReason::PUMP_BUSY, AnnunciationType::SYSTEM_ISSUE};
            }
            if (decision.allowed)
            {
                mSafetySupervisor.setActiveMode(PumpActiveMode::CALIBRATING);
                mSafetySupervisor.setPrimed(false);
                mSafetySupervisor.setPlungerRetracted(false);
                syncPlungerStateToLedger();
            }
        }
    }

    if (canceledBeforeStart)
    {
        LOG_INF("Dropping queued calibration superseded by StopBolus");
        return;
    }

    if (!decision.allowed)
    {
        emitRejection(decision, 0.0f);
        return;
    }

    publishTherapySnapshot();
    mPumpDevice.onCalibrateRequest();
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
        utils::lock_guard lock(mMutex);
        syncPendingSafetyStateLocked();
        mSafetySupervisor.setUsbConnected(mUsbConnected.load(std::memory_order_acquire));
        const time_t now = mClock.now();
        clockSync = syncPumpClockLocked(now);
        decision = mSafetySupervisor.evaluateTempBasal(request.rateUph, request.durationMinutes, now);
        if (decision.allowed)
        {
            decision = checkTempBasalStartLocked(request.start, now);
        }
        if (decision.allowed)
        {
            const float maxRate = mSafetySupervisor.getLimits().maxBasalRateUph;
            accrueBasalLocked(now);
            if (!mBasalScheduler.getTempBasalRate().active)
            {
                logTbrEndedLocked(false, now); // It ran out since the last basal tick
            }
            if (!mBasalScheduler.startTbr(request.rateUph, request.durationMinutes, now, maxRate))
            {
                decision = SafetyDecision{false, SafetyRejectReason::INVALID_INPUT, std::nullopt};
            }
            else
            {
                mTbrFromPhone = request.request.source == RequestSource::PHONE;
                logTbrStartedLocked(request, now);
            }
        }
        else
        {
            logRejectionAlarmLocked(decision, request.rateUph, now);
        }
    }

    dispatchClockSyncEvents(clockSync, false);
    const bool isStartConflict =
        decision.reason == SafetyRejectReason::TBR_ACTIVE || decision.reason == SafetyRejectReason::NO_ACTIVE_TBR;
    if (!decision.allowed && !isStartConflict) // The answer is enough for the sender to solve that
    {
        emitRejection(decision, request.rateUph);
    }
    answer(request.request, RequestKind::TEMP_BASAL, decision);
    publishTherapySnapshot();
}

bool PumpService::isTempBasalRunningLocked(time_t now) const
{
    // One that has just run out stays active until the next basal tick
    return mBasalScheduler.isTbrActive() && mBasalScheduler.getTempBasalRate().endTimestamp > now;
}

SafetyDecision PumpService::checkTempBasalStartLocked(TempBasalStart start, time_t now) const
{
    const bool isRunning = isTempBasalRunningLocked(now);
    if (start == TempBasalStart::NEW_ONLY && isRunning)
    {
        return refuse(SafetyRejectReason::TBR_ACTIVE);
    }
    if (start == TempBasalStart::CHANGE_ONLY && !isRunning)
    {
        return refuse(SafetyRejectReason::NO_ACTIVE_TBR);
    }
    return ACCEPTED;
}

bool PumpService::cancelTbrLocked(time_t now)
{
    accrueBasalLocked(now);
    const bool wasActive = mBasalScheduler.isTbrActive();
    mBasalScheduler.cancelTbr();
    if (wasActive)
    {
        logTbrEndedLocked(true, now);
    }
    return wasActive;
}

void PumpService::handleHistoryPageRequest(const RequestHistoryPage &request)
{
    HistoryPage page{request.firstSequence};
    {
        utils::lock_guard lock(mMutex);
        page.valid =
            mLedger.ensureLogComplete() &&
            mLedger.readLogPageBySequence(request.firstSequence, page.entries.data(), page.entries.size(), page.count);
    }
    mDispatcher.dispatch(page);
}

void PumpService::handleCancelTempBasal(const RequestId &request)
{
    const bool isFromPhone = request.source == RequestSource::PHONE;
    SafetyDecision decision = ACCEPTED;
    {
        utils::lock_guard lock(mMutex);
        const time_t now = mClock.now();
        if (isFromPhone && !isTempBasalRunningLocked(now))
        {
            decision = refuse(SafetyRejectReason::NO_ACTIVE_TBR);
        }
        else if (cancelTbrLocked(now))
        {
            logEffectiveBasalRateIfChangedLocked(now);
        }
    }
    if (!isFromPhone) // The phone does this often, a notice every time would teach the user to ignore them
    {
        emitAnnunciation(AnnunciationType::TBR_CANCELED, false);
    }
    answer(request, RequestKind::CANCEL_TEMP_BASAL, decision);
    publishTherapySnapshot();
}

void PumpService::handleBasalProfileUpdate(const BasalProfileUpdate &update)
{
    SafetyDecision decision = ACCEPTED;
    {
        utils::lock_guard lock(mMutex);
        const uint8_t activeTemplate = mLedger.getBasalTemplates().activeTemplate;
        const uint8_t target = (update.templateNumber == 0U) ? activeTemplate : update.templateNumber;
        if (!BasalProfileTemplates::isValidTemplateNumber(target))
        {
            decision = refuse(SafetyRejectReason::INVALID_INPUT);
        }
        else if ((update.expectedRevision != 0U && update.expectedRevision != mLedger.getBasalTemplateRevision()) ||
                 (update.request.source == RequestSource::PUMP_SCREEN && target != activeTemplate))
        {
            decision = refuse(SafetyRejectReason::STALE_REQUEST);
        }
        else
        {
            decision = mSafetySupervisor.evaluateBasalProfile(update.profile);
        }

        const time_t now = mClock.now();
        if (decision.allowed && !flushBasalHistoryLocked(now, BasalProfileTemplates::maskFor(target)))
        {
            decision = STORAGE_REJECTION;
        }
        if (decision.allowed)
        {
            if (target == activeTemplate)
            {
                accrueBasalLocked(now);
            }
            const int rc = mLedger.saveBasalTemplate(target, update.profile);
            if (rc != 0)
            {
                decision = STORAGE_REJECTION;
            }
            else
            {
                if (target == activeTemplate && !syncBasalSchedulerLocked())
                {
                    decision = STORAGE_REJECTION;
                }
                mPhoneProfileChanges +=
                    (update.request.source == RequestSource::PHONE && target == activeTemplate) ? 1U : 0U;
                (void)flushBasalHistoryLocked(now);
                logEffectiveBasalRateIfChangedLocked(now);
            }
        }
    }

    finishBasalTemplateRequest(update.request, RequestKind::BASAL_PROFILE, decision);
}

void PumpService::handleBasalTemplateActivate(const BasalTemplateActivate &request)
{
    SafetyDecision decision = ACCEPTED;
    {
        utils::lock_guard lock(mMutex);
        const time_t now = mClock.now();
        const auto &templates = mLedger.getBasalTemplates();
#ifdef CONFIG_IB_SHELL
        const bool hadNoActiveTemplate = mNoActiveBasalTemplateForTest;
        const uint8_t previousTemplate = hadNoActiveTemplate ? 0U : templates.activeTemplate;
#else
        const uint8_t previousTemplate = templates.activeTemplate;
#endif
        const uint8_t targetMask = BasalProfileTemplates::maskFor(request.templateNumber);
        const bool targetNeedsClamp =
            (templates.configuredMask() & targetMask) != 0U &&
            !templates.slot(request.templateNumber).isValid(mSafetySupervisor.getLimits().maxBasalRateUph);
        accrueBasalLocked(now);
        BasalTemplateCommit commit{};
        const int rc = (targetNeedsClamp && !flushBasalHistoryLocked(now, targetMask))
                           ? -EIO
                           : mLedger.activateBasalTemplate(request.templateNumber, &commit);
        if (rc == -EINVAL)
        {
            decision = refuse(SafetyRejectReason::INVALID_INPUT);
        }
        else if (rc != 0)
        {
            decision = STORAGE_REJECTION;
        }
        else
        {
            if (!syncBasalSchedulerLocked())
            {
                decision = STORAGE_REJECTION;
            }
#ifdef CONFIG_IB_SHELL
            mNoActiveBasalTemplateForTest = false;
            const bool activeChanged = commit.activeChanged || hadNoActiveTemplate;
#else
            const bool activeChanged = commit.activeChanged;
#endif
            mPhoneProfileChanges += (request.request.source == RequestSource::PHONE && activeChanged) ? 1U : 0U;
            (void)flushBasalHistoryLocked(now);
            if (activeChanged)
            {
                (void)mLedger.appendLog(LedgerEventType::BASAL_TEMPLATE_ACTIVATED, 0.0f,
                                        static_cast<uint16_t>(TemplateType::BASAL_RATE_PROFILE), now,
                                        history_detail::pack(previousTemplate, request.templateNumber));
            }
            logEffectiveBasalRateIfChangedLocked(now);
        }
    }

    finishBasalTemplateRequest(request.request, RequestKind::BASAL_TEMPLATE_ACTIVATE, decision);
}

#ifdef CONFIG_IB_SHELL
void PumpService::handleClearActiveBasalTemplate()
{
    bool cleared = false;
    {
        utils::lock_guard lock(mMutex);
        const time_t now = mClock.now();
        const bool isRunning = mStartupState.load() == StartupState::READY && mSafetySupervisor.isDeliveryReady(now) &&
                               mDeviceTherapyState == TherapyControlState::RUN;
        if (isRunning)
        {
            LOG_WRN("ClearActiveBasalTemplate refused while therapy is running");
            return;
        }
        mNoActiveBasalTemplateForTest = true;
        cleared = true;
    }
    if (cleared)
    {
        publishTherapySnapshot();
    }
}
#endif

void PumpService::handleBasalTemplateReset(const BasalTemplateReset &request)
{
    SafetyDecision decision = ACCEPTED;
    {
        utils::lock_guard lock(mMutex);
        const time_t now = mClock.now();
        const int rc = flushBasalHistoryLocked(now, request.templateMask)
                           ? mLedger.resetBasalTemplates(request.templateMask)
                           : -EIO;
        if (rc == -EINVAL)
        {
            decision = refuse(SafetyRejectReason::INVALID_INPUT);
        }
        else if (rc != 0)
        {
            decision = STORAGE_REJECTION;
        }
    }

    finishBasalTemplateRequest(request.request, RequestKind::BASAL_TEMPLATE_RESET, decision);
}

void PumpService::finishBasalTemplateRequest(const RequestId &request, RequestKind kind, const SafetyDecision &decision)
{
    if (decision.allowed)
    {
        publishTherapySnapshot();
    }
    else
    {
        emitRejection(decision, 0.0f);
    }
    answer(request, kind, decision);
}

void PumpService::handleBasalTemplateRead(const BasalTemplateRead &request)
{
    BasalTemplateView view{request.request, request.templateNumber, false, SafetyRejectReason::INVALID_INPUT};
    {
        utils::lock_guard lock(mMutex);
        const auto &templates = mLedger.getBasalTemplates();
        view.revision = mLedger.getBasalTemplateRevision();
        if ((templates.configuredMask() & BasalProfileTemplates::maskFor(request.templateNumber)) != 0U)
        {
            view.profile = templates.slot(request.templateNumber);
            view.accepted = true;
            view.reason = SafetyRejectReason::NONE;
        }
    }
    mDispatcher.dispatch(view);
}

SafetyDecision PumpService::updateSafetyLimitsLocked(const SafetyLimits &limits, bool &clampedActiveBasal,
                                                     bool &stateChanged)
{
    clampedActiveBasal = false;
    stateChanged = false;
    const time_t now = mClock.now();
    accrueBasalLocked(now);
    const bool hadTbr = mBasalScheduler.isTbrActive();

    BasalTemplateCommit commit{};
    const int limitsRc = mLedger.saveSafetyLimits(limits, &commit);
    if (limitsRc != 0)
    {
        return SafetyDecision{false, SafetyRejectReason::STORAGE_ERROR, AnnunciationType::SYSTEM_ISSUE};
    }
    stateChanged = true;
    (void)mSafetySupervisor.setLimits(limits);
    const bool synced = syncBasalSchedulerLocked();
    clampedActiveBasal =
        mBasalScheduler.enforceMaxBasalRate(limits.maxBasalRateUph) || (commit.changedProfilesMask != 0U);
    if (hadTbr && !mBasalScheduler.isTbrActive())
    {
        logTbrEndedLocked(true, now);
    }
    if (synced)
    {
        (void)flushBasalHistoryLocked(now);
        logEffectiveBasalRateIfChangedLocked(now);
        return ACCEPTED;
    }
    return SafetyDecision{false, SafetyRejectReason::STORAGE_ERROR, AnnunciationType::SYSTEM_ISSUE};
}

void PumpService::handleSafetyLimitsUpdate(const SafetyLimitsUpdate &update)
{
    SafetyDecision decision = ACCEPTED;
    bool clampedActiveBasal = false;
    bool stateChanged = false;
    {
        utils::lock_guard lock(mMutex);
        const PumpActiveMode activeMode = mSafetySupervisor.getActiveMode();
        if (activeMode != PumpActiveMode::IDLE && activeMode != PumpActiveMode::FAULT_LOCKOUT &&
            activeMode != PumpActiveMode::DELIVERING_BASAL)
        {
            decision = refuse(SafetyRejectReason::PUMP_BUSY);
        }
        else if (!update.limits.isValid())
        {
            decision = refuse(SafetyRejectReason::INVALID_INPUT);
        }
        else
        {
            decision = updateSafetyLimitsLocked(update.limits, clampedActiveBasal, stateChanged);
        }
    }

    if (!decision.allowed)
    {
        emitRejection(decision, 0.0f);
    }
    if (clampedActiveBasal)
    {
        emitAnnunciation(AnnunciationType::MAX_DELIVERY, false);
    }
    if (decision.allowed || stateChanged)
    {
        bool lowChanged = false;
        bool lowNow = false;
        bool hitEmpty = false;
        bool storageError = false;
        {
            utils::lock_guard lock(mMutex);
            evaluateReservoirBoundsLocked(hitEmpty, lowChanged, lowNow, storageError);
        }
        if (storageError)
        {
            emitRejection(SafetyDecision{false, SafetyRejectReason::STORAGE_ERROR, AnnunciationType::SYSTEM_ISSUE},
                          0.0f);
        }
        if (lowChanged)
        {
            emitAnnunciation(AnnunciationType::RESERVOIR_LOW, !lowNow);
        }
        publishTherapySnapshot();
    }
}

void PumpService::handleUsbStateSync()
{
    const bool connected = mUsbConnected.load(std::memory_order_acquire);
    const bool abortedOnAttach = mUsbAbortObserved.exchange(false, std::memory_order_acq_rel);
    bool shouldAbortActive = false;
    bool needLateStop = false;
    bool clearUsbSystemIssue = false;
    {
        utils::lock_guard lock(mMutex);
        const bool wasConnected = mSafetySupervisor.isUsbConnected();
        mSafetySupervisor.setUsbConnected(connected);
        if (connected)
        {
            const PumpActiveMode mode = mSafetySupervisor.getActiveMode();
            const bool activeNow = (mode == PumpActiveMode::DELIVERING_BOLUS ||
                                    mode == PumpActiveMode::DELIVERING_BASAL || mode == PumpActiveMode::PRIMING);
            shouldAbortActive = abortedOnAttach || activeNow;
            needLateStop = activeNow && !abortedOnAttach;
            if (shouldAbortActive)
            {
                mUsbSystemIssueActive = true;
            }
            if (!wasConnected && !shouldAbortActive)
            {
                const time_t now = mClock.now();
                (void)appendAnnunciationLogLocked(LedgerEventType::ALARM, 0.0f, AnnunciationType::SYSTEM_ISSUE,
                                                  (now > 0) ? now : 0, AnnunciationEventState::AUDIT);
            }
        }
        else
        {
            mBasalScheduler.resetAnchor();
            mUsbSystemIssueActive = false;
            if (!hasAnySystemIssueCauseLocked() && mAlarmAudio.isTracking(AnnunciationType::SYSTEM_ISSUE))
            {
                clearUsbSystemIssue = true;
            }
        }
    }

    if (connected)
    {
        LOG_WRN("USB-C connected: wear interlock engaged");
        if (needLateStop)
        {
            mPumpDevice.onStopBolusRequest();
        }
        if (shouldAbortActive)
        {
            emitAnnunciation(AnnunciationType::SYSTEM_ISSUE, false);
        }
    }
    else if (clearUsbSystemIssue)
    {
        emitAnnunciation(AnnunciationType::SYSTEM_ISSUE, true);
    }
    publishTherapySnapshot();
}

void PumpService::handleClockJumpAcknowledge()
{
    ClockSyncSideEffects clockSync{};
    bool clearedJump = false;
    {
        utils::lock_guard lock(mMutex);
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
            mLedger.setClockTrusted(true);
            mLedger.restartDayAfterClockCorrection(now);
            (void)mLedger.checkDailyRollover(now);
            mReferenceTimeLogged = true;
            (void)mLedger.appendLog(LedgerEventType::REFERENCE_TIME, 0.0f, ReferenceTimeCode::CLOCK_ACKNOWLEDGED, now);
            clearedJump = true;
        }
    }

    dispatchClockSyncEvents(clockSync, false);
    if (clearedJump)
    {
        emitAnnunciation(AnnunciationType::DATE_TIME_ISSUE, true);
    }
    publishTherapySnapshot();
}

void PumpService::handleSetClock(const SetClock &request)
{
    if (request.time < SafetySupervisor::MIN_PLAUSIBLE_EPOCH)
    {
        LOG_ERR("Refusing to set the clock to %lld", static_cast<long long>(request.time));
        return;
    }
    // At once, so whoever set the clock reads the new time back. The worker then checks for a jump.
    if (!mClock.set(request.time))
    {
        LOG_ERR("Failed to set the clock");
        {
            utils::lock_guard lock(mMutex);
            mClockWriteFailed = true;
        }
        emitAnnunciation(AnnunciationType::DATE_TIME_ISSUE, false);
        return;
    }
    bool clearWriteFailure = false;
    {
        utils::lock_guard lock(mMutex);
        (void)mLedger.markDateTimeChanged();
        if (mClockWriteFailed)
        {
            mClockWriteFailed = false;
            clearWriteFailure = !mSafetySupervisor.isClockJumpLatched() && mSafetySupervisor.isClockReady(mClock.now());
        }
    }
    if (clearWriteFailure)
    {
        emitAnnunciation(AnnunciationType::DATE_TIME_ISSUE, true);
    }
    mDispatcher.dispatch(CurrentTimeChanged{static_cast<uint8_t>(CtsAdjustReason::MANUAL_TIME_UPDATE)});
    (void)k_work_submit_to_queue(&mWorkQueue, &mSnapshotWork.work);
}

void PumpService::handleStateRequest()
{
    const auto startupState = mStartupState.load();
    if (startupState == StartupState::ABORTED)
    {
        {
            utils::lock_guard lock(mMutex);
            mSafetySupervisor.latchFault(FaultLockoutFlags::STORAGE);
        }
        emitAnnunciation(AnnunciationType::SYSTEM_ISSUE, false);
        publishTherapySnapshot();
        return;
    }
    if (!mLedgerLoadAttempted)
    {
        return;
    }
    ClockSyncSideEffects clockSync{};
    bool saved = true;
    {
        utils::lock_guard lock(mMutex);
        const time_t now = mClock.now();
        clockSync = syncPumpClockLocked(now);
        (void)flushBasalHistoryLocked(now);
        saved = evaluatePhoneTimeZoneLocked(now);
    }
    dispatchClockSyncEvents(clockSync, true);
    if (!saved)
    {
        reportTimeZoneSaveFailure();
    }
    publishTherapySnapshot();
}

void PumpService::handleTimeZoneCommand(const ServiceCommand &cmd)
{
    bool saved = true;
    uint8_t adjustReason = 0U;
    {
        utils::lock_guard lock(mMutex);
        const time_t now = mClock.now();
        const auto offsetsAt = [now](const TimeZoneSetting &setting) -> std::pair<int32_t, int32_t> {
            if (!setting.isValid())
            {
                return {0, 0};
            }
            if (setting.source == TimeZoneSource::PLACE)
            {
                const TimeZone zone = setting.zone();
                const int32_t stdMin = zone.standardOffsetMinutes;
                const int32_t dstMin = local_time::offsetSeconds(zone, now) / 60 - stdMin;
                return {stdMin, dstMin};
            }
            return {setting.offsets.standardOffsetMinutes, setting.offsets.dstOffsetMinutes};
        };
        const auto [prevStd, prevDst] = offsetsAt(mTimeZones.setting());
        TimeZoneManager updated = mTimeZones;
        switch (cmd.type)
        {
        case CommandType::SET_TIME_ZONE:
            if (!updated.choose(cmd.payload.timeZone))
            {
                LOG_ERR("Refusing an invalid time zone");
                return;
            }
            saved = saveTimeZoneLocked(updated, now);
            break;
        case CommandType::SET_CONFIRM_PHONE_TIME_ZONE:
            updated.setConfirmPhoneZone(cmd.payload.confirmPhoneZone);
            saved = saveTimeZoneLocked(updated, now);
            break;
        case CommandType::REFUSE_PHONE_TIME_ZONE:
            mTimeZones.refusePhoneZone();
            break;
        case CommandType::PHONE_TIME_ZONE_REPORT:
            if (!mTimeZones.onPhoneReport(cmd.payload.phoneZone))
            {
                LOG_ERR("Ignoring an invalid time zone from the phone");
                return;
            }
            saved = evaluatePhoneTimeZoneLocked(now);
            break;
        default:
            LOG_ERR("Not a time zone command: %u", static_cast<unsigned>(cmd.type));
            return;
        }
        const auto [newStd, newDst] = offsetsAt(mTimeZones.setting());
        if (newStd != prevStd)
        {
            adjustReason |= static_cast<uint8_t>(CtsAdjustReason::CHANGE_OF_TIME_ZONE) |
                            static_cast<uint8_t>(CtsAdjustReason::MANUAL_TIME_UPDATE);
        }
        if (newDst != prevDst)
        {
            adjustReason |= static_cast<uint8_t>(CtsAdjustReason::CHANGE_OF_DST_OFFSET) |
                            static_cast<uint8_t>(CtsAdjustReason::MANUAL_TIME_UPDATE);
        }
    }
    if (!saved)
    {
        reportTimeZoneSaveFailure();
    }
    publishTherapySnapshot();
    if (adjustReason != 0U)
    {
        mDispatcher.dispatch(CurrentTimeChanged{adjustReason});
    }
}

int64_t PumpService::elapsedSinceBasalLocked(int64_t nowUptime) const
{
    return (mBasalScheduler.isAnchored() && mLastBasalUptimeSec >= 0)
               ? std::max<int64_t>(0, nowUptime - mLastBasalUptimeSec)
               : -1;
}

void PumpService::accrueBasalLocked(time_t now)
{
    if (mSafetySupervisor.isTherapyStopped())
    {
        return; // No insulin for this time
    }
    const int64_t nowUptime = mClock.uptimeSeconds();
    if (mBasalScheduler.accrue(now, mSafetySupervisor.getLimits().maxBasalRateUph, elapsedSinceBasalLocked(nowUptime)))
    {
        mLastBasalUptimeSec = nowUptime;
    }
}

void PumpService::changeBasalTimeZoneLocked(const TimeZoneSetting &setting, time_t now)
{
    if (!mTimeZones.setting().isValid())
    {
        // The rate was not known before the first time zone, so nothing from that time counts
        mBasalScheduler.resetAnchor();
        mBasalScheduler.setTimeZone(setting.zone());
        return;
    }
    const int64_t nowUptime = mClock.uptimeSeconds();
    if (mBasalScheduler.changeTimeZone(setting.zone(), now, mSafetySupervisor.getLimits().maxBasalRateUph,
                                       elapsedSinceBasalLocked(nowUptime)))
    {
        mLastBasalUptimeSec = nowUptime;
    }
}

bool PumpService::saveTimeZoneLocked(const TimeZoneManager &updated, time_t now)
{
    (void)mLedger.checkDailyRollover(now); // Close a finished day before midnight moves
    if (mLedger.setTimeZoneSetting(updated.setting()) != 0)
    {
        return false; // Keep the old one: after a restart the pump would go back to it anyway
    }
    changeBasalTimeZoneLocked(updated.setting(), now);
    mTimeZones = updated;
    LOG_INF("Time zone saved, now %d min from UTC",
            static_cast<int>(local_time::offsetSeconds(updated.setting().zone(), now) / 60));
    mSafetySupervisor.setTimeZoneKnown(updated.setting().isValid());
    logOffsetIfChangedLocked(now);
    logEffectiveBasalRateIfChangedLocked(now);
    return true;
}

bool PumpService::evaluatePhoneTimeZoneLocked(time_t now)
{
    // Whether daylight saving time applies depends on the date, so wait until the clock is right
    if (!mSafetySupervisor.isTimeValid(now))
    {
        return true;
    }
    TimeZoneManager updated = mTimeZones;
    const TimeZoneManager::PhoneResult result = updated.evaluatePhone(now);
    if (result == TimeZoneManager::PhoneResult::NOTHING || result == TimeZoneManager::PhoneResult::ASK_USER)
    {
        if (result == TimeZoneManager::PhoneResult::ASK_USER)
        {
            LOG_INF("The phone is in another time zone: the user has to confirm it");
        }
        mTimeZones = updated;
        return true;
    }
    if (!saveTimeZoneLocked(updated, now))
    {
        mTimeZones.discardReport();
        return false;
    }
    if (result == TimeZoneManager::PhoneResult::CHANGED)
    {
        ++mPhoneZoneChanges;
    }
    return true;
}

void PumpService::reportTimeZoneSaveFailure()
{
    emitRejection(SafetyDecision{false, SafetyRejectReason::STORAGE_ERROR, AnnunciationType::SYSTEM_ISSUE}, 0.0f);
}

void PumpService::logOffsetIfChangedLocked(time_t now)
{
    if (!mSafetySupervisor.isClockReady(now))
    {
        return;
    }
    const int32_t offsetSec = local_time::offsetSeconds(mTimeZones.setting().zone(), now);
    if (mLastOffsetSec.has_value() && *mLastOffsetSec != offsetSec)
    {
        const float minutes = static_cast<float>(offsetSec / 60);
        (void)mLedger.appendLog(LedgerEventType::REFERENCE_TIME, minutes, ReferenceTimeCode::OFFSET_CHANGED, now);
    }
    mLastOffsetSec = offsetSec;
}

void PumpService::handleAnnunciationIdBaseUpdated(uint16_t firstId)
{
    utils::lock_guard lock(mMutex);
    mFirstAnnunciationId = firstId;
    mAnnunciationIdBaseReady = true;
    for (uint8_t i = 0U; i < mPendingAnnunciationLogCount; ++i)
    {
        const PendingAnnunciationLog &p = mPendingAnnunciationLogs[i];
        const auto id = static_cast<uint16_t>(mFirstAnnunciationId + p.seq);
        (void)mLedger.appendLog(p.type, 0.0f, static_cast<uint16_t>(p.annunciation), p.now,
                                history_detail::pack(id, p.state));
    }
    mPendingAnnunciationLogCount = 0U;
}

void PumpService::handleStorageFaultReset()
{
    SafetyDecision decision{true, SafetyRejectReason::NONE, std::nullopt};
    bool clearedLockout = false;
    uint8_t newlyLatchedFaults = FaultLockoutFlags::NONE;
    {
        utils::lock_guard lock(mMutex);
        if (!mSafetySupervisor.hasFault(FaultLockoutFlags::STORAGE))
        {
            return;
        }
        const uint8_t faultsBefore =
            static_cast<uint8_t>(mSafetySupervisor.getFaultLockoutMask() & FaultLockoutFlags::PERSISTED_MASK);
        const int rc = mLedger.resetCorruptedState(mClock.now());

        // Always merge any faults recovered from flash into SafetySupervisor, even if another key failed
        const uint8_t recoveredFaults = mLedger.getLatchedFaults();
        if (recoveredFaults != FaultLockoutFlags::NONE)
        {
            mSafetySupervisor.latchFault(recoveredFaults);
        }
        newlyLatchedFaults = static_cast<uint8_t>(recoveredFaults & ~faultsBefore);

        if (rc != 0)
        {
            LOG_ERR("StorageFaultReset failed (%d); remaining in fault lockout", rc);
            decision = SafetyDecision{false, SafetyRejectReason::STORAGE_ERROR, AnnunciationType::SYSTEM_ISSUE};
        }
        else if (mFaultPersistDirty)
        {
            const uint8_t persistedMask = static_cast<uint8_t>(
                (mSafetySupervisor.getFaultLockoutMask() | recoveredFaults) & FaultLockoutFlags::PERSISTED_MASK);
            const int faultRc = mLedger.saveLatchedFaults(persistedMask);
            if (faultRc != 0)
            {
                LOG_ERR("StorageFaultReset failed persisting dirty fault mask (%d); remaining in STORAGE lockout",
                        faultRc);
                decision = SafetyDecision{false, SafetyRejectReason::STORAGE_ERROR, AnnunciationType::SYSTEM_ISSUE};
            }
            else
            {
                const int tbrRc = closeUnclosedTbrOnBootLocked();
                if (tbrRc != 0)
                {
                    LOG_ERR("StorageFaultReset failed closing orphaned TBR (%d); remaining in STORAGE lockout", tbrRc);
                    decision = SafetyDecision{false, SafetyRejectReason::STORAGE_ERROR, AnnunciationType::SYSTEM_ISSUE};
                }
                else
                {
                    mFaultPersistDirty = false;
                    mSafetySupervisor.clearFault(FaultLockoutFlags::STORAGE);
                    syncStateFromLedgerLocked();
                    clearedLockout = true;
                    LOG_WRN("StorageFaultReset succeeded: dirty faults persisted and storage lockout cleared");
                }
            }
        }
        else
        {
            const int tbrRc = closeUnclosedTbrOnBootLocked();
            if (tbrRc != 0)
            {
                LOG_ERR("StorageFaultReset failed closing orphaned TBR (%d); remaining in STORAGE lockout", tbrRc);
                decision = SafetyDecision{false, SafetyRejectReason::STORAGE_ERROR, AnnunciationType::SYSTEM_ISSUE};
            }
            else
            {
                mSafetySupervisor.clearFault(FaultLockoutFlags::STORAGE);
                syncStateFromLedgerLocked();
                clearedLockout = true;
                LOG_WRN("StorageFaultReset succeeded: storage lockout cleared (corrupted keys reset, pump unprimed)");
            }
        }
    }

    if ((newlyLatchedFaults & FaultLockoutFlags::OCCLUSION) != 0U)
    {
        emitAnnunciation(AnnunciationType::OCCLUSION_DETECTED, false);
    }
    if ((newlyLatchedFaults & FaultLockoutFlags::HARDWARE) != 0U)
    {
        emitAnnunciation(AnnunciationType::MECHANICAL_ISSUE, false);
    }
    if ((newlyLatchedFaults & FaultLockoutFlags::RESERVOIR_EMPTY) != 0U)
    {
        emitAnnunciation(AnnunciationType::RESERVOIR_EMPTY, false);
    }
    if ((newlyLatchedFaults & FaultLockoutFlags::MAGNETIC) != 0U)
    {
        emitAnnunciation(AnnunciationType::MAGNETIC_FAULT, false);
    }

    if (!decision.allowed)
    {
        emitRejection(decision, 0.0f);
    }
    else if (clearedLockout)
    {
        auto expected = StartupState::RECOVERY_REQUIRED;
        if (mStartupState.compare_exchange_strong(expected, StartupState::READY))
        {
            armBasalTick();
        }
        bool clearSystemIssue = false;
        {
            utils::lock_guard lock(mMutex);
            (void)flushBasalHistoryLocked(mClock.now());
            clearSystemIssue = !hasAnySystemIssueCauseLocked();
        }
        if (clearSystemIssue)
        {
            emitAnnunciation(AnnunciationType::SYSTEM_ISSUE, true);
        }
    }
    publishTherapySnapshot();
}

void PumpService::handleAlarmAcknowledge(const AlarmAcknowledge &ack, bool hasExpectedSequence,
                                         uint16_t expectedSequence)
{
    AlarmAudioAction action{};
    bool listChanged = false;
    bool applied = false;
    {
        utils::lock_guard lock(mMutex);
        const auto currentSeq = mActiveAnnunciations.sequenceOf(ack.annunciation);
        if (currentSeq.has_value() && (!hasExpectedSequence || *currentSeq == expectedSequence))
        {
            applied = true;
            const int64_t nowUptime = mClock.uptimeSeconds();
            bool clearWriteFailureAlarm = false;
            if (ack.annunciation == AnnunciationType::SYSTEM_ISSUE)
            {
                mReconcileSystemIssueActive = false;
                if (!hasAnySystemIssueCauseLocked() && !mSafetySupervisor.isUsbConnected())
                {
                    action = mAlarmAudio.onAlarmCleared(ack.annunciation, nowUptime);
                }
                else
                {
                    action = mAlarmAudio.onAlarmAcknowledged(ack.annunciation, nowUptime);
                }
            }
            else if (ack.annunciation == AnnunciationType::DATE_TIME_ISSUE && mClockWriteFailed &&
                     !mSafetySupervisor.isClockJumpLatched() && mSafetySupervisor.isClockReady(mClock.now()))
            {
                mClockWriteFailed = false;
                clearWriteFailureAlarm = true;
                action = mAlarmAudio.onAlarmCleared(ack.annunciation, nowUptime);
            }
            else
            {
                action = mAlarmAudio.onAlarmAcknowledged(ack.annunciation, nowUptime);
            }
            const bool allowClearSystemIssue =
                !mSafetySupervisor.isFaulted() && !mSafetySupervisor.isUsbConnected() && !mTherapyStopUnsaved;
            listChanged = clearWriteFailureAlarm
                              ? mActiveAnnunciations.updateAnnunciation(ack.annunciation, true)
                              : mActiveAnnunciations.acknowledgeAnnunciation(ack.annunciation, allowClearSystemIssue);
            clearSnoozeForLocked(ack.annunciation);
            syncAnnunciationSeqMirrorLocked();
        }
    }
    if (!applied)
    {
        answer(ack.request, RequestKind::ALARM_ACK, refuse(SafetyRejectReason::NO_ACTIVE_ANNUNCIATION));
        return;
    }
    executeAudioAction(action);
    if (listChanged)
    {
        publishTherapySnapshot();
    }
    answer(ack.request, RequestKind::ALARM_ACK, ACCEPTED);
}

void PumpService::handleAlarmSnooze(const AlarmSnooze &snooze, bool hasExpectedSequence, uint16_t expectedSequence)
{
    AlarmAudioAction action{};
    bool applied = false;
    {
        utils::lock_guard lock(mMutex);
        const auto currentSeq = mActiveAnnunciations.sequenceOf(snooze.annunciation);
        if (currentSeq.has_value() && (!hasExpectedSequence || *currentSeq == expectedSequence))
        {
            const int64_t nowUptime = mClock.uptimeSeconds();
            if (snoozeAnnunciationLocked(snooze.annunciation, nowUptime))
            {
                applied = true;
                action = mAlarmAudio.onAlarmSnoozed(snooze.annunciation, nowUptime);
            }
        }
    }
    if (!applied)
    {
        answer(snooze.request, RequestKind::ALARM_SNOOZE, refuse(SafetyRejectReason::NO_ACTIVE_ANNUNCIATION));
        return;
    }
    executeAudioAction(action);
    publishTherapySnapshot();
    answer(snooze.request, RequestKind::ALARM_SNOOZE, ACCEPTED);
}

void PumpService::handleHmiAudioRequest(const HmiAudioRequest &req)
{
    bool allowed = false;
    {
        utils::lock_guard lock(mMutex);
        allowed = mAlarmAudio.canPlayHmiChime(req.tone);
    }
    if (allowed)
    {
        mPumpDevice.playAudioTone(req.tone);
    }
}

void PumpService::handleClearPersistedFault(uint8_t faultFlag, AnnunciationType annunciation)
{
    SafetyDecision decision{true, SafetyRejectReason::NONE, std::nullopt};
    bool cleared = false;
    {
        utils::lock_guard lock(mMutex);
        if (!mSafetySupervisor.hasFault(faultFlag))
        {
            return;
        }

        const uint8_t remainingMask = static_cast<uint8_t>((mSafetySupervisor.getFaultLockoutMask() & ~faultFlag) &
                                                           FaultLockoutFlags::PERSISTED_MASK);
        const int rc = mLedger.saveLatchedFaults(remainingMask);
        if (rc != 0)
        {
            LOG_ERR("Failed persisting fault clear (flag=0x%02x, rc=%d)", static_cast<unsigned>(faultFlag), rc);
            mSafetySupervisor.latchFault(FaultLockoutFlags::STORAGE);
            decision = SafetyDecision{false, SafetyRejectReason::STORAGE_ERROR, AnnunciationType::SYSTEM_ISSUE};
        }
        else
        {
            mSafetySupervisor.clearFault(faultFlag);
            const time_t now = mClock.now();
            (void)appendAnnunciationLogLocked(LedgerEventType::FAULT, 0.0f, annunciation, (now > 0) ? now : 0,
                                              AnnunciationEventState::CONFIRMED);
            cleared = true;
            LOG_WRN("Cleared persisted fault lockout (flag=0x%02x)", static_cast<unsigned>(faultFlag));
        }
    }

    if (!decision.allowed)
    {
        emitRejection(decision, 0.0f);
    }
    else if (cleared)
    {
        emitAnnunciation(annunciation, true);
    }
    publishTherapySnapshot();
}

void PumpService::handleClearMagneticFault()
{
    bool needsReconcile = false;
    {
        utils::lock_guard lock(mMutex);
        if (!mSafetySupervisor.hasFault(FaultLockoutFlags::MAGNETIC))
        {
            return;
        }
        needsReconcile = mLedger.hasPendingReconciliation();
    }

    const MagneticCheckResult check = mPumpDevice.checkMagneticField();
    if (check != MagneticCheckResult::OK)
    {
        LOG_WRN("Refusing ClearMagneticFault: sensor check returned %u", static_cast<unsigned>(check));
        emitRejection(
            SafetyDecision{false, SafetyRejectReason::MAGNETIC_INTERFERENCE, AnnunciationType::MAGNETIC_FAULT}, 0.0f);
        publishTherapySnapshot();
        return;
    }

    std::optional<float> trustedLevel = std::nullopt;
    if (needsReconcile)
    {
        trustedLevel = mPumpDevice.readTrustedReservoirLevel();
        if (!trustedLevel.has_value())
        {
            LOG_WRN("Refusing ClearMagneticFault: trusted reservoir level unavailable for pending reconciliation");
            emitRejection(
                SafetyDecision{false, SafetyRejectReason::MAGNETIC_INTERFERENCE, AnnunciationType::MAGNETIC_FAULT},
                0.0f);
            publishTherapySnapshot();
            return;
        }
    }

    bool emitReconcileAlert = false;
    bool stillPending = false;
    if (trustedLevel.has_value())
    {
        utils::lock_guard lock(mMutex);
        if (mLedger.hasPendingReconciliation())
        {
            emitReconcileAlert = reconcileFromTrustedLevelLocked(*trustedLevel, mClock.now());
            stillPending = mLedger.hasPendingReconciliation();
            if (!stillPending)
            {
                mSafetySupervisor.setReservoirState(mSafetySupervisor.isReservoirAttached(), true, *trustedLevel);
                syncPlungerStateToLedger();
            }
        }
    }
    if (stillPending)
    {
        LOG_ERR("Refusing ClearMagneticFault: pending reconciliation failed to persist");
        emitRejection(SafetyDecision{false, SafetyRejectReason::STORAGE_ERROR, AnnunciationType::SYSTEM_ISSUE}, 0.0f);
        publishTherapySnapshot();
        return;
    }
    if (emitReconcileAlert)
    {
        emitAnnunciation(AnnunciationType::SYSTEM_ISSUE, false);
    }

    handleClearPersistedFault(FaultLockoutFlags::MAGNETIC, AnnunciationType::MAGNETIC_FAULT);
}

bool PumpService::reconcileFromTrustedLevelLocked(float levelUnits, time_t now)
{
    mLedger.setClockTrusted(mSafetySupervisor.isTimeValid(now));
    const ReconciliationResult rec = mLedger.reconcileAfterReboot(levelUnits, now);
    if (rec.hadInFlight && !rec.alreadyCommitted)
    {
        LOG_WRN("Reconciled interrupted delivery after reboot: %.2f U / %.2f U",
                static_cast<double>(rec.reconciledUnits), static_cast<double>(rec.requestedUnits));
        mReconcileSystemIssueActive = true;
        return true;
    }
    return false;
}

void PumpService::checkIdleMagneticField()
{
    bool needsReconcile = false;
    {
        utils::lock_guard lock(mMutex);
        const PumpActiveMode mode = mSafetySupervisor.getActiveMode();
        const bool idleForCheck = (mode == PumpActiveMode::IDLE || mode == PumpActiveMode::FAULT_LOCKOUT);
        if (!idleForCheck || mSafetySupervisor.hasFault(FaultLockoutFlags::MAGNETIC))
        {
            return;
        }
        needsReconcile = mLedger.hasPendingReconciliation();
    }

    const MagneticCheckResult check = mPumpDevice.checkMagneticField();
    std::optional<float> trustedLevel = std::nullopt;
    if (needsReconcile && (check == MagneticCheckResult::OK || check == MagneticCheckResult::POSITION_MISMATCH))
    {
        trustedLevel = mPumpDevice.readTrustedReservoirLevel();
    }

    bool raiseWarning = false;
    bool clearWarning = false;
    bool escalateFault = false;
    bool storageError = false;
    bool emitReconcileAlert = false;
    {
        utils::lock_guard lock(mMutex);
        if (mSafetySupervisor.hasFault(FaultLockoutFlags::MAGNETIC))
        {
            return;
        }
        const int64_t nowUptime = mClock.uptimeSeconds();
        const time_t now = mClock.now();

        if (trustedLevel.has_value() && mLedger.hasPendingReconciliation())
        {
            emitReconcileAlert = reconcileFromTrustedLevelLocked(*trustedLevel, now);
            mSafetySupervisor.setReservoirState(mSafetySupervisor.isReservoirAttached(), true, *trustedLevel);
            syncPlungerStateToLedger();
        }

        if (check == MagneticCheckResult::OK)
        {
            if (mMagneticInterferenceSinceUptimeSec.has_value() && !mLedger.hasPendingReconciliation())
            {
                mMagneticInterferenceSinceUptimeSec.reset();
                mSafetySupervisor.setMagneticInterference(false);
                mBasalScheduler.resetAnchor();
                clearWarning = true;
            }
        }
        else if (check == MagneticCheckResult::ANOMALY || mMagneticInterferenceSinceUptimeSec.has_value())
        {
            if (!mMagneticInterferenceSinceUptimeSec.has_value())
            {
                mMagneticInterferenceSinceUptimeSec = nowUptime;
                mSafetySupervisor.setMagneticInterference(true);
                raiseWarning = true;
            }
            else if ((nowUptime - *mMagneticInterferenceSinceUptimeSec) >= MAGNETIC_ESCALATION_SEC)
            {
                mMagneticInterferenceSinceUptimeSec.reset();
                mSafetySupervisor.setMagneticInterference(false);
                mSafetySupervisor.latchFault(FaultLockoutFlags::MAGNETIC);
                const uint8_t persistedMask =
                    static_cast<uint8_t>(mSafetySupervisor.getFaultLockoutMask() & FaultLockoutFlags::PERSISTED_MASK);
                if (mLedger.saveLatchedFaults(persistedMask) != 0)
                {
                    mSafetySupervisor.latchFault(FaultLockoutFlags::STORAGE);
                    mFaultPersistDirty = true;
                    storageError = true;
                }
                clearWarning = true;
                escalateFault = true;
            }
        }
    }

    if (raiseWarning)
    {
        emitAnnunciation(AnnunciationType::MAGNETIC_INTERFERENCE, false);
    }
    if (clearWarning)
    {
        emitAnnunciation(AnnunciationType::MAGNETIC_INTERFERENCE, true);
    }
    if (escalateFault)
    {
        emitAnnunciation(AnnunciationType::MAGNETIC_FAULT, false);
    }
    if (storageError)
    {
        emitRejection(SafetyDecision{false, SafetyRejectReason::STORAGE_ERROR, AnnunciationType::SYSTEM_ISSUE}, 0.0f);
    }
    if (emitReconcileAlert)
    {
        emitAnnunciation(AnnunciationType::SYSTEM_ISSUE, false);
    }
}

void PumpService::hardwareFaultDetected(AnnunciationType fault)
{
    uint8_t flag = FaultLockoutFlags::NONE;
    if (fault == AnnunciationType::OCCLUSION_DETECTED)
    {
        flag = FaultLockoutFlags::OCCLUSION;
    }
    else if (fault == AnnunciationType::MECHANICAL_ISSUE)
    {
        flag = FaultLockoutFlags::HARDWARE;
    }
    else if (fault == AnnunciationType::RESERVOIR_EMPTY)
    {
        flag = FaultLockoutFlags::RESERVOIR_EMPTY;
    }
    else if (fault == AnnunciationType::MAGNETIC_FAULT)
    {
        flag = FaultLockoutFlags::MAGNETIC;
    }
    else
    {
        return;
    }

    // Immediate fail-closed stop and lock-free pending fault latch (never dropped by full command queue)
    mStopGeneration.fetch_add(1U, std::memory_order_acq_rel);
    mPendingHardwareFaultMask.fetch_or(flag, std::memory_order_acq_rel);
    mPumpDevice.onStopBolusRequest();

    const int submitRc = k_work_submit_to_queue(&mWorkQueue, &mFaultWork.work);
    if (submitRc < 0)
    {
        LOG_ERR("Failed to submit hardware fault work: %d", submitRc);
    }
}

void PumpService::handlePendingHardwareFaults()
{
    if (!mLedgerLoadAttempted)
    {
        return;
    }
    const uint8_t mask = mPendingHardwareFaultMask.exchange(FaultLockoutFlags::NONE, std::memory_order_acq_rel);
    if (mask == FaultLockoutFlags::NONE)
    {
        return;
    }

    bool storageError = false;
    bool clearMagneticWarning = false;
    {
        utils::lock_guard lock(mMutex);
        mSafetySupervisor.latchFault(mask);
        if ((mask & FaultLockoutFlags::RESERVOIR_EMPTY) != 0U)
        {
            mRetractedSinceEmpty = false;
        }
        if ((mask & FaultLockoutFlags::MAGNETIC) != 0U)
        {
            clearMagneticWarning = mMagneticInterferenceSinceUptimeSec.has_value();
            mMagneticInterferenceSinceUptimeSec.reset();
            mSafetySupervisor.setMagneticInterference(false);
        }
        const uint8_t persistedMask =
            static_cast<uint8_t>(mSafetySupervisor.getFaultLockoutMask() & FaultLockoutFlags::PERSISTED_MASK);
        const int rc = mLedger.saveLatchedFaults(persistedMask);
        if (rc != 0)
        {
            LOG_ERR("Failed persisting hardware fault mask (0x%02x, rc=%d)", static_cast<unsigned>(persistedMask), rc);
            mSafetySupervisor.latchFault(FaultLockoutFlags::STORAGE);
            mFaultPersistDirty = true;
            storageError = true;
        }
        else
        {
            mFaultPersistDirty = false;
        }
    }

    if (clearMagneticWarning)
    {
        emitAnnunciation(AnnunciationType::MAGNETIC_INTERFERENCE, true);
    }
    if ((mask & FaultLockoutFlags::OCCLUSION) != 0U)
    {
        emitAnnunciation(AnnunciationType::OCCLUSION_DETECTED, false);
    }
    if ((mask & FaultLockoutFlags::HARDWARE) != 0U)
    {
        emitAnnunciation(AnnunciationType::MECHANICAL_ISSUE, false);
    }
    if ((mask & FaultLockoutFlags::RESERVOIR_EMPTY) != 0U)
    {
        emitAnnunciation(AnnunciationType::RESERVOIR_EMPTY, false);
    }
    if ((mask & FaultLockoutFlags::MAGNETIC) != 0U)
    {
        emitAnnunciation(AnnunciationType::MAGNETIC_FAULT, false);
    }
    if (storageError)
    {
        emitRejection(SafetyDecision{false, SafetyRejectReason::STORAGE_ERROR, AnnunciationType::SYSTEM_ISSUE}, 0.0f);
    }
    publishTherapySnapshot();
}

void PumpService::tickAudio()
{
    AlarmAudioAction action{};
    bool snoozeExpired = false;
    {
        utils::lock_guard lock(mMutex);
        const int64_t nowUptime = mClock.uptimeSeconds();
        action = mAlarmAudio.tick(nowUptime);
        snoozeExpired = expireAnnunciationSnoozesLocked(nowUptime);
    }
    executeAudioAction(action);
    if (snoozeExpired)
    {
        publishTherapySnapshot();
    }
}

void PumpService::evaluateReservoirBoundsLocked(bool &hitEmpty, bool &lowChanged, bool &lowNow, bool &storageError)
{
    if (mFaultPersistDirty)
    {
        const uint8_t persistedMask =
            static_cast<uint8_t>(mSafetySupervisor.getFaultLockoutMask() & FaultLockoutFlags::PERSISTED_MASK);
        if (mLedger.saveLatchedFaults(persistedMask) == 0)
        {
            mFaultPersistDirty = false;
        }
    }

    if (mSafetySupervisor.isReservoirEmpty())
    {
        if (!mSafetySupervisor.hasFault(FaultLockoutFlags::RESERVOIR_EMPTY))
        {
            mSafetySupervisor.latchFault(FaultLockoutFlags::RESERVOIR_EMPTY);
            mRetractedSinceEmpty = false;
            const uint8_t persistedMask =
                static_cast<uint8_t>(mSafetySupervisor.getFaultLockoutMask() & FaultLockoutFlags::PERSISTED_MASK);
            const int rc = mLedger.saveLatchedFaults(persistedMask);
            if (rc != 0)
            {
                LOG_ERR("Failed persisting RESERVOIR_EMPTY lockout (%d)", rc);
                mSafetySupervisor.latchFault(FaultLockoutFlags::STORAGE);
                mFaultPersistDirty = true;
                storageError = true;
            }
            hitEmpty = true;
        }
        if (mLowReservoirActive)
        {
            mLowReservoirActive = false;
            lowChanged = true;
            lowNow = false;
        }
        return;
    }

    const bool isLow = mSafetySupervisor.isReservoirLow();
    if (isLow != mLowReservoirActive)
    {
        mLowReservoirActive = isLow;
        lowChanged = true;
        lowNow = isLow;
    }
}

bool PumpService::updateLocalTimeLocked(time_t now)
{
    (void)mLedger.checkDailyRollover(now);
    const bool saved = evaluatePhoneTimeZoneLocked(now);
    logOffsetIfChangedLocked(now);
    return saved;
}

void PumpService::logBasalRateLocked(bool tbrExpired, time_t now)
{
    if (tbrExpired)
    {
        logTbrEndedLocked(false, now);
    }
    logEffectiveBasalRateIfChangedLocked(now);
}

void PumpService::tickBasal()
{
    const auto state = mStartupState.load();
    if (state != StartupState::READY && state != StartupState::RECOVERY_REQUIRED)
    {
        return;
    }
    checkIdleMagneticField();

    const uint32_t stopGeneration = mStopGeneration.load(std::memory_order_acquire);
    BasalTickResult tickResult{};
    ClockSyncSideEffects clockSync{};
    SafetyDecision decision{true, SafetyRejectReason::NONE, std::nullopt};
    bool shouldDeliver = false;
    bool zoneSaved = true;
    bool stopReminderDue = false;
    bool tbrEndNotice = false;
    uint32_t deliveryId = 0U;
    time_t now = 0;

    {
        utils::lock_guard lock(mMutex);
        syncPendingSafetyStateLocked();
        mSafetySupervisor.setUsbConnected(mUsbConnected.load(std::memory_order_acquire));
        now = mClock.now();
        clockSync = syncPumpClockLocked(now);
        (void)flushBasalHistoryLocked(now);
        saveTherapyStopLocked();
        tickResult = tickSchedulerLocked(now);
        tbrEndNotice =
            clockSync.tbrCanceled || (tickResult.tbrExpired && (!mTbrFromPhone || tickResult.clockJumpDetected));
        stopReminderDue = isStopReminderDueLocked();
        if (now > 0)
        {
            zoneSaved = updateLocalTimeLocked(now);
            logBasalRateLocked(tickResult.tbrExpired, now);
        }
        if (state == StartupState::READY && tickResult.unitsToDeliver > 0.0f)
        {
            bool canceledBeforeStart = (mStopGeneration.load(std::memory_order_acquire) != stopGeneration);
            const float carryoverCap =
                std::min(BasalScheduler::MAX_BUSY_CARRYOVER_UNITS, mSafetySupervisor.getLimits().maxSingleBolusUnits);
            if (!canceledBeforeStart)
            {
                decision = mSafetySupervisor.evaluateBasalMicroBolus(tickResult.unitsToDeliver, now);
                if (decision.allowed)
                {
                    shouldDeliver = beginDeliveryLocked(DeliveryKind::BASAL, tickResult.unitsToDeliver, now,
                                                        StartConditions{stopGeneration}, canceledBeforeStart, decision);
                    deliveryId = mLedger.getInFlightDelivery().deliveryId;
                }
            }
            if (shouldDeliver)
            {
                mBasalScheduler.clampAccumulatedUnits(carryoverCap);
            }
            else if (canceledBeforeStart)
            {
                mBasalScheduler.refundUnits(tickResult.unitsToDeliver, carryoverCap);
                decision = SafetyDecision{false, SafetyRejectReason::PUMP_BUSY, std::nullopt};
            }
            else if (decision.reason == SafetyRejectReason::PUMP_BUSY)
            {
                mBasalScheduler.refundUnits(tickResult.unitsToDeliver, carryoverCap);
            }
            else
            {
                const float totalMissed = tickResult.unitsToDeliver + mBasalScheduler.clearAccumulatedUnits();
                (void)mLedger.appendLog(LedgerEventType::BASAL_MISSED, totalMissed,
                                        static_cast<uint16_t>(decision.reason), now);
            }
        }
    }

    updateUnsavedStopAlarm();
    if (stopReminderDue)
    {
        mPumpDevice.playAudioTone(AudioTone::WARNING_ALARM);
    }
    if (!zoneSaved)
    {
        reportTimeZoneSaveFailure();
    }
    if (tbrEndNotice)
    {
        emitAnnunciation(AnnunciationType::TBR_OVER, false);
    }
    if (tickResult.clockJumpDetected || clockSync.jumpLatched)
    {
        emitAnnunciation(AnnunciationType::DATE_TIME_ISSUE, false);
    }

    if (tickResult.unitsToDeliver > 0.0f)
    {
        if (shouldDeliver)
        {
            startDeviceBolus(tickResult.unitsToDeliver, now, deliveryId, stopGeneration);
        }
        else if (decision.reason != SafetyRejectReason::PUMP_BUSY)
        {
            emitRejection(decision, tickResult.unitsToDeliver);
        }
    }
    publishTherapySnapshot();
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
    bool hitEmpty = false;
    bool lowChanged = false;
    bool lowNow = false;
    bool clearedEmptyLockout = false;
    bool clearReservoirIssue = false;
    bool clearPrimingIssue = false;
    bool clearInfusionSetIncomplete = false;
    bool storageError = false;
    bool raiseMagneticWarning = false;
    {
        utils::lock_guard lock(mMutex);
        syncPendingSafetyStateLocked();
        const bool wasAttached = mSafetySupervisor.isReservoirAttached();
        const bool wasPrimed = mSafetySupervisor.isPrimed();
        const bool reportedAnomaly = status.magneticAnomaly.value_or(false);

        if (reportedAnomaly && !mSafetySupervisor.hasFault(FaultLockoutFlags::MAGNETIC) &&
            !mMagneticInterferenceSinceUptimeSec.has_value())
        {
            mMagneticInterferenceSinceUptimeSec = mClock.uptimeSeconds();
            mSafetySupervisor.setMagneticInterference(true);
            raiseMagneticWarning = true;
        }

        const bool attached = status.reservoirAttached.value_or(wasAttached);
        const bool explicitlyUncalibrated = status.calibrated.has_value() && !(*status.calibrated);
        const bool trustedLevelPresent =
            !explicitlyUncalibrated && !reportedAnomaly && status.reservoirLevel.has_value();
        const bool levelKnown = trustedLevelPresent ? true : mSafetySupervisor.isReservoirLevelKnown();
        const float levelUnits =
            trustedLevelPresent ? status.reservoirLevel->toFloat() : mSafetySupervisor.getReservoirLevelUnits();

        const PumpActiveMode currentMode = mSafetySupervisor.getActiveMode();
        const bool notInLiveMotion =
            (currentMode == PumpActiveMode::IDLE || currentMode == PumpActiveMode::FAULT_LOCKOUT);
        if (mLedger.hasPendingReconciliation() && notInLiveMotion && trustedLevelPresent)
        {
            emitReconcileAlert = reconcileFromTrustedLevelLocked(levelUnits, mClock.now());
        }

        mSafetySupervisor.setReservoirState(attached, levelKnown, levelUnits);
        if (status.therapyControlState.has_value())
        {
            mDeviceTherapyState = *status.therapyControlState;
        }
        if (status.operationalState.has_value())
        {
            mOperationalState = *status.operationalState;
        }
        if (status.calibrated.has_value())
        {
            mSafetySupervisor.setCalibrated(*status.calibrated);
        }
        if (status.primed.has_value())
        {
            mSafetySupervisor.setPrimed(*status.primed);
        }
        if (status.retractCompleted.has_value())
        {
            mSafetySupervisor.setPlungerRetracted(*status.retractCompleted);
        }

        if (attached && mAlarmAudio.isTracking(AnnunciationType::RESERVOIR_ISSUE))
        {
            clearReservoirIssue = true;
        }
        if (mSafetySupervisor.isPrimed())
        {
            if (mAlarmAudio.isTracking(AnnunciationType::PRIMING_ISSUE))
            {
                clearPrimingIssue = true;
            }
            if (mAlarmAudio.isTracking(AnnunciationType::INFUSION_SET_INCOMPLETE))
            {
                clearInfusionSetIncomplete = true;
            }
        }

        bool statePersisted = false;
        if (status.operationalState.has_value())
        {
            const OperationalState opState = *status.operationalState;
            const PumpActiveMode mode = mSafetySupervisor.getActiveMode();
            const bool opIdle = (opState == OperationalState::READY || opState == OperationalState::STANDBY);
            if (opIdle && mode == PumpActiveMode::RETRACTING)
            {
                if (status.retractCompleted.value_or(false))
                {
                    mRetractedSinceEmpty = true;
                }
                mSafetySupervisor.setActiveMode(PumpActiveMode::IDLE);
                syncPlungerStateToLedger();
                statePersisted = true;
            }
            else if (opIdle && mode == PumpActiveMode::PRIMING)
            {
                if (status.primed.value_or(false))
                {
                    const float primeConsumed = std::max(0.0f, mPrimeStartReservoirUnits - levelUnits);
                    (void)mLedger.appendLog(LedgerEventType::PRIME, primeConsumed, 0U, mClock.now());
                    if (mSafetySupervisor.hasFault(FaultLockoutFlags::RESERVOIR_EMPTY) && mRetractedSinceEmpty &&
                        levelKnown && levelUnits > 0.0f)
                    {
                        const uint8_t remainingMask = static_cast<uint8_t>(
                            (mSafetySupervisor.getFaultLockoutMask() & ~FaultLockoutFlags::RESERVOIR_EMPTY) &
                            FaultLockoutFlags::PERSISTED_MASK);
                        const int rc = mLedger.saveLatchedFaults(remainingMask);
                        if (rc == 0)
                        {
                            mSafetySupervisor.clearFault(FaultLockoutFlags::RESERVOIR_EMPTY);
                            mRetractedSinceEmpty = false;
                            mFaultPersistDirty = false;
                            clearedEmptyLockout = true;
                        }
                        else
                        {
                            LOG_ERR("Failed persisting RESERVOIR_EMPTY clear (%d); retaining lockout", rc);
                            mSafetySupervisor.latchFault(FaultLockoutFlags::STORAGE);
                            mFaultPersistDirty = true;
                            storageError = true;
                        }
                    }
                }
                mSafetySupervisor.setActiveMode(PumpActiveMode::IDLE);
                mDeliveryOrPrimeActive.store(false, std::memory_order_release);
                syncPlungerStateToLedger();
                statePersisted = true;
            }
        }

        evaluateReservoirBoundsLocked(hitEmpty, lowChanged, lowNow, storageError);

        if (!statePersisted &&
            (mSafetySupervisor.isReservoirAttached() != wasAttached || mSafetySupervisor.isPrimed() != wasPrimed))
        {
            syncPlungerStateToLedger();
        }
    }

    if (hitEmpty)
    {
        mStopGeneration.fetch_add(1U, std::memory_order_acq_rel);
        mPumpDevice.onStopBolusRequest();
        emitAnnunciation(AnnunciationType::RESERVOIR_EMPTY, false);
    }
    if (clearedEmptyLockout)
    {
        emitAnnunciation(AnnunciationType::RESERVOIR_EMPTY, true);
    }
    if (clearReservoirIssue)
    {
        emitAnnunciation(AnnunciationType::RESERVOIR_ISSUE, true);
    }
    if (clearPrimingIssue)
    {
        emitAnnunciation(AnnunciationType::PRIMING_ISSUE, true);
    }
    if (clearInfusionSetIncomplete)
    {
        emitAnnunciation(AnnunciationType::INFUSION_SET_INCOMPLETE, true);
    }
    if (storageError)
    {
        emitRejection(SafetyDecision{false, SafetyRejectReason::STORAGE_ERROR, AnnunciationType::SYSTEM_ISSUE}, 0.0f);
    }
    if (lowChanged)
    {
        emitAnnunciation(AnnunciationType::RESERVOIR_LOW, !lowNow);
    }
    if (emitReconcileAlert)
    {
        emitAnnunciation(AnnunciationType::SYSTEM_ISSUE, false);
    }
    if (raiseMagneticWarning)
    {
        emitAnnunciation(AnnunciationType::MAGNETIC_INTERFERENCE, false);
    }
    publishTherapySnapshot();
}

void PumpService::bolusProgressUpdate(const BolusProgressUpdate &update)
{
    LOG_DBG("Bolus progress update: requested %.2f, delivered %.2f, timestamp %lld",
            static_cast<double>(update.requestedAmount), static_cast<double>(update.deliveredAmount),
            static_cast<long long>(update.deliveredTimestamp));

    ClockSyncSideEffects clockSync{};
    BolusProgressUpdate enriched = update;
    bool hitEmpty = false;
    bool lowChanged = false;
    bool lowNow = false;
    bool storageError = false;
    {
        utils::lock_guard lock(mMutex);
        syncPendingSafetyStateLocked(); // Saves a stop before the result of the delivery that it ended
        const time_t effectiveTs = (update.deliveredTimestamp > 0) ? update.deliveredTimestamp : mClock.now();
        clockSync = syncPumpClockLocked(effectiveTs);
        if (mLedger.hasPendingReconciliation())
        {
            enriched.kind = mLedger.getInFlightDelivery().kind;
            enriched.bolusId = (enriched.kind == DeliveryKind::BOLUS)
                                   ? DeliveryLedger::bolusId(mLedger.getInFlightDelivery().deliveryId)
                                   : 0U;
            const float remainingReservoir =
                std::max(0.0f, mLedger.getInFlightDelivery().startReservoirUnits - update.deliveredAmount);
            mSafetySupervisor.setReservoirState(mSafetySupervisor.isReservoirAttached(),
                                                mSafetySupervisor.isReservoirLevelKnown(), remainingReservoir);
            if (update.completed)
            {
                const bool aborted = (update.deliveredAmount + 1e-4f) < update.requestedAmount;
                const bool byFault = aborted && mSafetySupervisor.isFaulted();
                (void)mLedger.commitDelivery(update.deliveredAmount, remainingReservoir, aborted, effectiveTs, byFault);
                if (enriched.kind == DeliveryKind::BASAL && update.deliveredAmount > 0.0f &&
                    mStopGeneration.load(std::memory_order_acquire) == mInFlightStartStopGeneration &&
                    !mSafetySupervisor.isFaulted() && !mSafetySupervisor.isTherapyStopped() &&
                    !mSafetySupervisor.isUsbConnected())
                {
                    const float carryoverCap = std::min(BasalScheduler::MAX_BUSY_CARRYOVER_UNITS,
                                                        mSafetySupervisor.getLimits().maxSingleBolusUnits);
                    mBasalScheduler.applyQuantizationResidual(update.requestedAmount - update.deliveredAmount,
                                                              carryoverCap);
                }
                mSafetySupervisor.setActiveMode(PumpActiveMode::IDLE);
                mDeliveryOrPrimeActive.store(false, std::memory_order_release);
            }
            else
            {
                (void)mLedger.updateInFlightDelivery(update.deliveredAmount, effectiveTs);
            }
            evaluateReservoirBoundsLocked(hitEmpty, lowChanged, lowNow, storageError);
        }
        else if (mSafetySupervisor.getActiveMode() == PumpActiveMode::DELIVERING_BASAL)
        {
            enriched.kind = DeliveryKind::BASAL;
            if (update.completed)
            {
                mSafetySupervisor.setActiveMode(PumpActiveMode::IDLE);
                mDeliveryOrPrimeActive.store(false, std::memory_order_release);
            }
        }
        else if (update.completed && mSafetySupervisor.getActiveMode() == PumpActiveMode::DELIVERING_BOLUS)
        {
            enriched.kind = DeliveryKind::BOLUS;
            mSafetySupervisor.setActiveMode(PumpActiveMode::IDLE);
            mDeliveryOrPrimeActive.store(false, std::memory_order_release);
        }
        if (update.completed)
        {
            mActiveBolusId.store(0U, std::memory_order_release);
        }
    }

    if (hitEmpty)
    {
        mStopGeneration.fetch_add(1U, std::memory_order_acq_rel);
        mPumpDevice.onStopBolusRequest();
        emitAnnunciation(AnnunciationType::RESERVOIR_EMPTY, false);
    }
    if (storageError)
    {
        emitRejection(SafetyDecision{false, SafetyRejectReason::STORAGE_ERROR, AnnunciationType::SYSTEM_ISSUE}, 0.0f);
    }
    if (lowChanged)
    {
        emitAnnunciation(AnnunciationType::RESERVOIR_LOW, !lowNow);
    }
    dispatchClockSyncEvents(clockSync, true);
    mDispatcher.dispatch<BolusProgressUpdate>(enriched);
    if (update.completed || hitEmpty || lowChanged || storageError)
    {
        publishTherapySnapshot();
    }
}

void PumpService::calibrationProgressUpdate(const CalibrationProgressUpdate &update)
{
    bool completedCalibration = false;
    {
        utils::lock_guard lock(mMutex);
        if (update.completed && mSafetySupervisor.getActiveMode() == PumpActiveMode::CALIBRATING)
        {
            mSafetySupervisor.setActiveMode(PumpActiveMode::IDLE);
            completedCalibration = true;
        }
    }

    mDispatcher.dispatch<CalibrationProgressUpdate>(update);
    if (completedCalibration)
    {
        publishTherapySnapshot();
    }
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
    return ZmsStorage::getDefault();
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
