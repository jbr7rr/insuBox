#ifndef PUMP_SERVICE_H
#define PUMP_SERVICE_H

#include <atomic>
#include <cstdint>
#include <events/EventDispatcher.h>
#include <pump/AlarmAudioManager.h>
#include <pump/BasalScheduler.h>
#include <pump/DeliveryLedger.h>
#include <pump/IPumpDevice.h>
#include <pump/SafetySupervisor.h>
#include <pump/TimeZoneManager.h>
#include <utils/IClock.h>
#include <utils/IStorage.h>
#include <utils/mutex.h>
#include <zephyr/kernel.h>

/**
 * @brief Class C pump service coordinating safety gating, basal scheduling, persistence, and actuation.
 */
class PumpService : public IPumpDeviceCallback
{
public:
    /**
     * @brief Construct PumpService with Kconfig-selected device, storage, clock, and workqueue.
     *
     * @param dispatcher Event dispatcher used for inter-service communication.
     */
    explicit PumpService(EventDispatcher &dispatcher);

    /**
     * @brief Construct PumpService with an injected pump device and default storage/clock/workqueue.
     *
     * @param dispatcher Event dispatcher used for inter-service communication.
     * @param pumpDevice Concrete or mock pump device implementation.
     */
    PumpService(EventDispatcher &dispatcher, IPumpDevice &pumpDevice);

    /**
     * @brief Construct PumpService with injected device, storage, and clock on the default workqueue.
     *
     * @param dispatcher Event dispatcher used for inter-service communication.
     * @param pumpDevice Concrete or mock pump device implementation.
     * @param storage Non-volatile storage backend for `DeliveryLedger`.
     * @param clock Wall-clock and monotonic uptime provider.
     */
    PumpService(EventDispatcher &dispatcher, IPumpDevice &pumpDevice, IStorage &storage, IClock &clock);

    /**
     * @brief Construct PumpService with all dependencies explicitly injected.
     *
     * @param dispatcher Event dispatcher used for inter-service communication.
     * @param pumpDevice Concrete or mock pump device implementation.
     * @param storage Non-volatile storage backend for `DeliveryLedger`.
     * @param clock Wall-clock and monotonic uptime provider.
     * @param workQueue Zephyr workqueue used to serialize pump commands and basal ticks.
     */
    PumpService(EventDispatcher &dispatcher, IPumpDevice &pumpDevice, IStorage &storage, IClock &clock,
                struct k_work_q &workQueue);

    /**
     * @brief Destroy the PumpService instance and cancel pending work items.
     */
    ~PumpService();

    /**
     * @brief Initialize the pump on its workqueue and wait for a bounded startup result.
     */
    void init();

    /**
     * @brief Evaluate one periodic basal scheduling tick and trigger a micro-bolus if due.
     */
    void tickBasal();

    /**
     * @brief Evaluate one Class C alarm audio cadence / bounded snooze tick.
     */
    void tickAudio();

    /**
     * @brief Block until all queued EventDispatcher commands have been processed on the service workqueue.
     */
    void flushCommands();

    /**
     * @brief Return a reference to the internal `AlarmAudioManager`.
     *
     * @return Const reference to the `AlarmAudioManager` instance.
     */
    const AlarmAudioManager &getAlarmAudioManager() const
    {
        return mAlarmAudio;
    }

    /**
     * @brief Return a reference to the internal `SafetySupervisor`.
     *
     * @return Reference to the `SafetySupervisor` instance.
     */
    SafetySupervisor &getSafetySupervisor()
    {
        return mSafetySupervisor;
    }

    /**
     * @brief Return a reference to the internal `BasalScheduler`.
     *
     * @return Reference to the `BasalScheduler` instance.
     */
    BasalScheduler &getBasalScheduler()
    {
        return mBasalScheduler;
    }

    /**
     * @brief Return a reference to the internal `DeliveryLedger`.
     *
     * @return Reference to the `DeliveryLedger` instance.
     */
    DeliveryLedger &getDeliveryLedger()
    {
        return mLedger;
    }

    /**
     * @brief Return whether startup failed.
     *
     * @return True after a submission failure, initialization error, or timeout.
     */
    bool hasInitFailure() const
    {
        return mInitFailed.load();
    }

protected:
    static constexpr size_t COMMAND_QUEUE_DEPTH = 8U;

    void pumpStatusUpdate(const PumpStatus &status) override;
    void bolusProgressUpdate(const BolusProgressUpdate &update) override;
    void calibrationProgressUpdate(const CalibrationProgressUpdate &update) override;
    void hardwareFaultDetected(AnnunciationType fault) override;

private:
    enum class StartupState : uint8_t
    {
        NOT_STARTED,
        STARTING,
        READY,
        RECOVERY_REQUIRED,
        ABORTED
    };

    static constexpr int32_t BASAL_TICK_INTERVAL_SEC = 60;
    static constexpr int32_t AUDIO_TICK_INTERVAL_SEC = 1;
    static constexpr int64_t MAGNETIC_ESCALATION_SEC = 5 * 60;
    static constexpr int64_t STOP_REMINDER_INTERVAL_SEC = 15 * 60;
    static constexpr int64_t MAX_REQUEST_WAIT_SEC = 10; ///< The phone gives up after 30 s and may ask again.
    static constexpr size_t HISTORY_PAGE_QUEUE_DEPTH = 1U;
    static constexpr uint8_t NO_PENDING_HMI_TONE = 0xFFU;
    enum class CommandType : uint8_t
    {
        BOLUS_REQUEST = 0U,
        RETRACT_REQUEST,
        PRIME_REQUEST,
        CALIBRATE_REQUEST,
        TEMP_BASAL_REQUEST,
        CANCEL_TEMP_BASAL,
        RESUME_THERAPY,
        BASAL_PROFILE_UPDATE,
        BASAL_TEMPLATE_ACTIVATE,
        BASAL_TEMPLATE_RESET,
        BASAL_TEMPLATE_READ,
        SAFETY_LIMITS_UPDATE,
        CLOCK_JUMP_ACK,
        STORAGE_FAULT_RESET,
        ALARM_ACK,
        ALARM_SNOOZE,
        CLEAR_OCCLUSION_FAULT,
        CLEAR_HARDWARE_FAULT,
        CLEAR_MAGNETIC_FAULT,
        SET_TIME_ZONE,
        PHONE_TIME_ZONE_REPORT,
        REFUSE_PHONE_TIME_ZONE,
        SET_CONFIRM_PHONE_TIME_ZONE,
        ANNUNCIATION_ID_BASE_UPDATED,
        CLEAR_ACTIVE_BASAL_TEMPLATE
    };

    struct ServiceCommand
    {
        CommandType type{CommandType::BOLUS_REQUEST};
        uint32_t stopGeneration{0U};
        int64_t receivedUptimeSec{0};
        RequestId request{};
        std::optional<RequestKind> answerKind{std::nullopt};
        uint16_t expectedAnnunciationSequence{0U};
        bool hasExpectedAnnunciationSequence{false};
        union Payload
        {
            BolusRequest bolus;
            TempBasalRequest tempBasal;
            BasalProfileUpdate basalProfile;
            BasalTemplateActivate basalTemplateActivate;
            BasalTemplateReset basalTemplateReset;
            BasalTemplateRead basalTemplateRead;
            SafetyLimitsUpdate safetyLimits;
            AlarmAcknowledge alarmAck;
            AlarmSnooze alarmSnooze;
            TimeZoneSetting timeZone;
            PhoneTimeZone phoneZone;
            bool confirmPhoneZone;
            uint16_t annunciationIdBase;
        } payload{};
    };

    struct PostLockEvents
    {
        static constexpr size_t MAX_ITEMS = 10U;
        std::array<PumpAnnunciationStatus, MAX_ITEMS> annunciations{};
        size_t count{0U};
        bool stopDevice{false};
        bool storageError{false};

        void emit(AnnunciationType type, bool cancel = false)
        {
            if (count < MAX_ITEMS)
            {
                annunciations[count++] = PumpAnnunciationStatus{type, cancel};
            }
        }
    };

    struct CommandWorkContainer
    {
        struct k_work work;
        PumpService *service;
    };

    struct BasalWorkContainer
    {
        struct k_work_delayable work;
        PumpService *service;
    };

    template <void (PumpService::*Method)()> void initWork(CommandWorkContainer &container)
    {
        container.service = this;
        k_work_init(&container.work,
                    [](struct k_work *work) { (CONTAINER_OF(work, CommandWorkContainer, work)->service->*Method)(); });
    }

    void subscribeEvents();
    bool subscribeDirectEvents();
    template <typename Event, typename Setter>
    bool subscribeAlarmCommand(CommandType type, RequestKind kind, Setter setter);
    template <typename PrepareFn, typename StartFn>
    void runMotorAction(uint32_t stopGeneration, const char *actionName, bool publishBeforeStart, PrepareFn prepare,
                        StartFn start);
    void enqueueCommand(const ServiceCommand &cmd);
    void enqueueCommand(CommandType type);
    void processQueuedCommands();
    void processHmiAudioWork();
    void processHistoryPageWork();
    void initializeOnWorkQueue();
    void abortStartup(int error);
    void armBasalTick();
    bool acceptsCommand(CommandType type) const;
    void dispatchCommand(const ServiceCommand &cmd);

    /// What can still stop a delivery or a resume between the first checks and the moment it takes effect.
    struct StartConditions
    {
        uint32_t stopGeneration{0U};
        int64_t latestUptimeSec{INT64_MAX};
        BolusActivationType activationType{BolusActivationType::UNDETERMINED}; ///< Only for the history.
    };

    struct ClockSyncSideEffects
    {
        bool jumpLatched{false};
        bool tbrCanceled{false};
    };

    void handleBolusRequest(const BolusRequest &request, const StartConditions &conditions);
    void handleStopBolus();
    void handleRetractRequest(uint32_t stopGeneration);
    void handlePrimeRequest(uint32_t stopGeneration);
    void handleCalibrateRequest(uint32_t stopGeneration);
    void handleTempBasalRequest(const TempBasalRequest &request);
    void handleCancelTempBasal(const RequestId &request);
    SafetyDecision checkTempBasalStartLocked(TempBasalStart start, time_t now) const;
    bool isTempBasalRunningLocked(time_t now) const;
    void handleCancelBolus(const CancelBolus &request);
    void handleStopTherapy(const StopTherapy &request);
    void handleStopTherapySync();
    void handleResumeTherapy(const RequestId &request, const StartConditions &conditions);
    void applyTherapyStopLocked();
    void saveTherapyStopLocked();
    void updateUnsavedStopAlarm();
    bool isStopReminderDueLocked();
    void answer(const RequestId &request, RequestKind kind, const SafetyDecision &decision, uint16_t bolusId = 0U);
    void refuseCommand(const ServiceCommand &cmd, SafetyRejectReason reason);
    BasalTickResult tickSchedulerLocked(time_t now);
    float effectiveBasalRateLocked(time_t now) const;
    bool cancelTbrLocked(time_t now);
    void logTbrStartedLocked(const TempBasalRequest &request, time_t now);
    void logTbrEndedLocked(bool canceled, time_t now);
    void handleHistoryPageRequest(const RequestHistoryPage &request);
    void handleBasalProfileUpdate(const BasalProfileUpdate &update);
    void handleBasalTemplateActivate(const BasalTemplateActivate &request);
    void handleBasalTemplateReset(const BasalTemplateReset &request);
    void handleBasalTemplateRead(const BasalTemplateRead &request);
    void handleClearActiveBasalTemplate();
    void handleSafetyLimitsUpdate(const SafetyLimitsUpdate &update);
    SafetyDecision updateSafetyLimitsLocked(const SafetyLimits &limits, bool &clampedActiveBasal, bool &stateChanged);
    bool syncBasalSchedulerLocked();
    bool flushBasalHistoryLocked(time_t now, uint8_t mask = BasalProfileTemplates::VALID_MASK);
    void finishBasalTemplateRequest(const RequestId &request, RequestKind kind, const SafetyDecision &decision);
    void handleUsbStateSync();
    void handleClockJumpAcknowledge();
    void handleSetClock(const SetClock &request);
    void handleTimeZoneCommand(const ServiceCommand &cmd);
    void handleStateRequest();
    int64_t elapsedSinceBasalLocked(int64_t nowUptime) const;
    void accrueBasalLocked(time_t now);
    void changeBasalTimeZoneLocked(const TimeZoneSetting &setting, time_t now);
    bool saveTimeZoneLocked(const TimeZoneManager &updated, time_t now);
    bool evaluatePhoneTimeZoneLocked(time_t now);
    void logOffsetIfChangedLocked(time_t now);
    bool updateLocalTimeLocked(time_t now);
    void logBasalRateLocked(bool tbrExpired, time_t now);
    void handleStorageFaultReset();
    void handleAnnunciationIdBaseUpdated(uint16_t firstId);
    void handleAlarmAcknowledge(const AlarmAcknowledge &ack, bool hasExpectedSequence, uint16_t expectedSequence);
    void handleAlarmSnooze(const AlarmSnooze &snooze, bool hasExpectedSequence, uint16_t expectedSequence);
    void handleHmiAudioRequest(const HmiAudioRequest &req);
    void handleClearPersistedFault(uint8_t faultFlag, AnnunciationType annunciation);
    void handleClearMagneticFault();
    void checkIdleMagneticField();
    bool reconcileFromTrustedLevelLocked(float levelUnits, time_t now);
    void handlePendingHardwareFaults();
    void handleAnnunciationAudio(const PumpAnnunciationStatus &status);
    void reconcileAnnunciationsLocked();
    void syncAnnunciationSeqMirrorLocked();
    std::optional<uint16_t> lookupAnnunciationSequence(AnnunciationType type);
    void clearSnoozeForLocked(AnnunciationType type);
    bool snoozeAnnunciationLocked(AnnunciationType type, int64_t nowUptimeSec);
    bool expireAnnunciationSnoozesLocked(int64_t nowUptimeSec);
    bool hasAnyActiveSnoozeLocked() const;
    void syncPendingSafetyStateLocked();
    bool hasAnySystemIssueCauseLocked() const;
    void emitAnnunciation(AnnunciationType type, bool cancel);
    void emitFaultAnnunciations(uint8_t mask);
    void flushPostLockEvents(const PostLockEvents &events);
    bool persistFaultMaskLocked(uint8_t mask, bool &storageError, bool markDirtyOnFailure = true);
    bool completeRetractOrPrimeLocked(const PumpStatus &status, bool levelKnown, float levelUnits,
                                      PostLockEvents &events);
    void executeAudioAction(const AlarmAudioAction &action);
    void evaluateReservoirBoundsLocked(PostLockEvents &events);
    void buildTherapySnapshotLocked(PumpTherapySnapshot &outSnapshot) const;
    void publishTherapySnapshot();
    ClockSyncSideEffects syncPumpClockLocked(time_t now);
    void syncStateFromLedgerLocked();
    bool beginDeliveryLocked(DeliveryKind kind, float units, time_t now, const StartConditions &conditions,
                             bool &canceledBeforeStart, SafetyDecision &decision);
    void dispatchClockSyncEvents(const ClockSyncSideEffects &clockSync, bool dispatchJump);
    void startDeviceBolus(float units, time_t timestamp, uint32_t deliveryId, uint32_t stopGeneration);
    void emitRejection(const SafetyDecision &decision, float requestedUnits);
    void syncPlungerStateToLedger();
    void logEffectiveBasalRateIfChangedLocked(time_t now);
    int closeUnclosedTbrOnBootLocked();
    int appendAnnunciationLogLocked(LedgerEventType type, float units, AnnunciationType annunciation, time_t now,
                                    uint16_t state = AnnunciationEventState::PENDING);

    EventDispatcher &mDispatcher;
    IPumpDevice &mPumpDevice;
    IClock &mClock;
    struct k_work_q &mWorkQueue;
    utils::mutex mMutex;
    DeliveryLedger mLedger;
    SafetySupervisor mSafetySupervisor;
    BasalScheduler mBasalScheduler;
    AlarmAudioManager mAlarmAudio;
    ActiveAnnunciations mActiveAnnunciations{};
    struct AnnunciationSnooze
    {
        uint16_t sequence{0U};
        int64_t untilSec{0};
    };
    std::array<AnnunciationSnooze, ActiveAnnunciations::MAX_ACTIVE_ANNUNCIATIONS> mAnnunciationSnoozes{};
    struct AnnunciationSeqEntry
    {
        AnnunciationType type{AnnunciationType::SYSTEM_ISSUE};
        uint16_t sequence{0U};
    };
    struct PendingAnnunciationLog
    {
        LedgerEventType type{LedgerEventType::ALARM};
        AnnunciationType annunciation{AnnunciationType::SYSTEM_ISSUE};
        uint16_t seq{0U};
        uint16_t state{AnnunciationEventState::PENDING};
        time_t now{0};
    };
    std::array<PendingAnnunciationLog, ActiveAnnunciations::MAX_ACTIVE_ANNUNCIATIONS> mPendingAnnunciationLogs{};
    uint8_t mPendingAnnunciationLogCount{0U};
    bool mAnnunciationIdBaseReady{false};
    utils::mutex mAnnunciationSeqMutex;
    std::array<AnnunciationSeqEntry, ActiveAnnunciations::MAX_ACTIVE_ANNUNCIATIONS> mAnnunciationSeqMirror{};
    uint8_t mAnnunciationSeqMirrorCount{0U};
    TimeZoneManager mTimeZones;
    CommandWorkContainer mCommandWork{};
    CommandWorkContainer mInitWork{};
    CommandWorkContainer mHmiAudioWork{};
    CommandWorkContainer mSnapshotWork{};
    CommandWorkContainer mHistoryPageWork{};
    CommandWorkContainer mUsbWork{};
    CommandWorkContainer mFaultWork{};
    CommandWorkContainer mStopTherapyWork{};
    BasalWorkContainer mBasalWork{};
    BasalWorkContainer mAudioWork{};
    struct k_msgq mCommandQueue{};
    alignas(4) uint8_t mCommandQueueBuf[COMMAND_QUEUE_DEPTH * sizeof(ServiceCommand)]{};
    struct k_msgq mHistoryPageQueue{};
    alignas(4) uint8_t mHistoryPageQueueBuf[HISTORY_PAGE_QUEUE_DEPTH * sizeof(RequestHistoryPage)]{};
    std::atomic<uint8_t> mPendingHmiAudioTone{NO_PENDING_HMI_TONE};
    std::atomic<uint32_t> mStopGeneration{0U};
    std::atomic<bool> mUsbConnected{false};
    std::atomic<bool> mClockAlarmActive{false};
    std::atomic<bool> mDeliveryOrPrimeActive{false};
    std::atomic<bool> mUsbAbortObserved{false};
    std::atomic<uint8_t> mPendingHardwareFaultMask{FaultLockoutFlags::NONE};
    struct k_sem mInitDone{};
    std::atomic<StartupState> mStartupState{StartupState::NOT_STARTED};
    std::atomic<bool> mInitFailed{false};
    bool mLedgerLoadAttempted{false};             ///< Used only on the pump workqueue.
    bool mBootStorageFailed{false};               ///< Read by init() only after the completion signal.
    std::atomic<bool> mStopTherapyPending{false}; ///< Stopped by the user, not handled by the work queue yet.
    std::atomic<uint32_t> mActiveBolusId{0U};     ///< Delivery ID of the running bolus, 0 for none.
    std::atomic<uint32_t> mCanceledBolusId{0U};   ///< Delivery ID of the last cancelled bolus.
    ActiveBolus mActiveBolus{};
    TherapyControlState mDeviceTherapyState{TherapyControlState::UNDETERMINED};
    OperationalState mOperationalState{OperationalState::UNDETERMINED};
    uint16_t mLastBolusId{0U};
    bool mTbrFromPhone{false};
    bool mTherapyStopUnsaved{false};
    bool mTherapyStopUnlogged{false};
    bool mUnsavedStopAlarm{false}; ///< The alarm for an unsaved stop was handled.
    int64_t mLastStopReminderUptimeSec{-1};
    int64_t mLastBasalUptimeSec{-1};
    bool mLowReservoirActive{false};
    bool mRetractedSinceEmpty{false};
    bool mUsbSystemIssueActive{false};
    bool mReconcileSystemIssueActive{false};
    bool mClockWriteFailed{false};
    bool mFaultPersistDirty{false};
    bool mBootTbrClosureDone{false};
    bool mReferenceTimeLogged{false};
    std::optional<int64_t> mMagneticInterferenceSinceUptimeSec{std::nullopt};
    std::optional<float> mLastLoggedBasalRateUph{std::nullopt};
    /// The temp basal whose end is not in the history yet.
    struct LoggedTbr
    {
        float rateUph{0.0f};
        int64_t startUptimeSec{0}; ///< Uptime, so setting the clock does not change how long it ran.
        int64_t changeUptimeSec{0};
        int64_t endUptimeSec{0};
    };
    std::optional<LoggedTbr> mLoggedTbr{std::nullopt};
    std::optional<int32_t> mLastOffsetSec{std::nullopt};
    uint32_t mPhoneZoneChanges{0U};
    uint32_t mPhoneProfileChanges{0U};
    uint32_t mSnapshotSequence{0U};
    uint32_t mInFlightStartStopGeneration{0U};
    uint16_t mFirstAnnunciationId{0U};
    float mPrimeStartReservoirUnits{0.0f};

    static IPumpDevice &getPumpDevice(IPumpDeviceCallback &pumpDeviceCallback);
    static IStorage &getDefaultStorage();
    static IClock &getDefaultClock();
    static struct k_work_q &getDefaultWorkQueue();
};

#endif // PUMP_SERVICE_H
