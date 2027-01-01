#ifndef DELIVERY_LEDGER_H
#define DELIVERY_LEDGER_H

#include <array>
#include <control/IdsEnums.h>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <optional>
#include <pump/HistoryTypes.h>
#include <pump/SafetyTypes.h>
#include <pump/TimeZoneSetting.h>
#include <utils/IStorage.h>

struct DeliveryRecord
{
    int64_t timestamp{0};
    float units{0.0f};
    DeliveryKind kind{DeliveryKind::BOLUS};
};

struct BasalBucket
{
    int64_t bucketStart{0};
    float units{0.0f};
};

struct InFlightDelivery
{
    bool active{false};
    DeliveryKind kind{DeliveryKind::BOLUS};
    BolusActivationType activationType{BolusActivationType::UNDETERMINED}; ///< For the history only.
    uint32_t deliveryId{0U};
    float requestedUnits{0.0f};
    float reportedDeliveredUnits{0.0f};
    float startReservoirUnits{0.0f};
    int64_t timestamp{0};
};
static_assert(sizeof(InFlightDelivery) == 32U, "Stored in flash: another size loses an interrupted delivery");

struct PlungerState
{
    float reservoirUnits{0.0f};
    bool reservoirKnown{false};
    bool primed{false};
    bool reservoirAttached{false};
};

struct ReconciliationResult
{
    bool hadInFlight{false};
    bool alreadyCommitted{false};
    float requestedUnits{0.0f};
    float reconciledUnits{0.0f};
    bool discrepancyDetected{false};
};

class DeliveryLedger
{
public:
    static constexpr size_t MAX_RECENT_BOLUSES = 32U;
    static constexpr size_t MAX_BASAL_BUCKETS = 32U; // 32 x 15 min = 480 min rolling history (basal + overflow boluses)
    static constexpr int64_t BASAL_BUCKET_SECONDS = 900;
    static constexpr size_t LOG_PAGE_ENTRIES = 32U;
    static constexpr size_t LOG_PAGE_COUNT = 73U; // A complete profile group stays in one page.
    static constexpr size_t MAX_LOG_ENTRIES = 2304U;

    /**
     * @brief Construct a DeliveryLedger backed by the given `IStorage` implementation.
     *
     * @param storage Non-volatile storage backend used to persist ledger records.
     */
    explicit DeliveryLedger(IStorage &storage);

    /**
     * @brief Initialize storage and load persisted ledger state.
     *
     * @return 0 on success (including clean first boot with `-ENOENT` keys), or a negative `errno` on storage or
     * corruption error.
     */
    int init();

    /**
     * @brief Explicit user-confirmed reset after a fatal storage/corruption lockout.
     *
     * Resets only keys that failed to load (preserving valid limits, basal profile, and event log) and marks the
     * plunger unprimed so the user must re-verify before delivery.
     *
     * @param now Current UTC wall-clock timestamp in seconds for the fault-reset log entry.
     * @return 0 on success, or a negative `errno` if storage cannot be initialized or written.
     */
    int resetCorruptedState(time_t now);

    /**
     * @brief Shift all stored delivery timestamps by @p deltaSec and persist so each delivery retains its real age.
     *
     * @param deltaSec Signed shift in seconds to apply to stored delivery timestamps.
     * @param now Current UTC wall-clock timestamp in seconds used to clamp shifted timestamps.
     * @return 0 on success, or a negative `errno` if persistence fails.
     */
    /**
     * @brief Shift stored delivery timestamps after a wall-clock correction.
     */
    int shiftDeliveryTimestamps(int64_t deltaSec, time_t now);

    /**
     * @brief Record that the wall clock was changed so the next emitted daily total sets its warning flag.
     *
     * @return 0 on success or if the warning is already latched/history is invalid, negative errno on storage error.
     */
    int markDateTimeChanged();

    /**
     * @brief Clamp any future-dated delivery timestamps down to @p now and persist.
     *
     * @param now Trusted UTC wall-clock timestamp in seconds.
     * @return 0 on success, or a negative `errno` if persistence fails.
     */
    int clampFutureDeliveryTimestamps(time_t now);

    /**
     * @brief Report whether the persisted basal profile had to be clamped to safety limits during `init()`.
     *
     * @return True if any segment was clamped during load, false otherwise.
     */
    bool wasBasalProfileClampedOnInit() const
    {
        return mBasalProfileClampedOnInit;
    }

    /**
     * @brief Write complete history groups for committed basal profile changes.
     * @param now Current UTC timestamp, or 0 if the clock is unavailable.
     * @return 0 when caught up, -EAGAIN while waiting for the clock or clamp, otherwise a storage error.
     */
    int flushBasalTemplateHistory(time_t now);

    /**
     * @brief Return the profiles with a history group still due.
     * @return Bit `(templateNumber - 1)` per pending slot.
     */
    uint8_t pendingBasalHistoryMask() const
    {
        return mBasalHistoryMask;
    }

    // --- Delivery lifecycle & brownout reconciliation ---

    /**
     * @brief Persist an in-flight delivery marker before actuating the motor.
     *
     * @param kind Delivery kind (bolus or basal micro-bolus).
     * @param requestedUnits Requested insulin volume in Units.
     * @param startReservoirUnits Reservoir volume in Units at delivery start.
     * @param timestamp UTC wall-clock timestamp in seconds.
     * @param activationType Where a bolus comes from, for the history.
     * @return 0 on success, or a negative `errno` on invalid parameters or storage failure.
     */
    int beginDelivery(DeliveryKind kind, float requestedUnits, float startReservoirUnits, time_t timestamp,
                      BolusActivationType activationType = BolusActivationType::UNDETERMINED);

    /**
     * @brief Update the reported delivered volume of the currently active in-flight delivery.
     *
     * @param deliveredUnits Cumulative units reported delivered so far.
     * @param timestamp UTC wall-clock timestamp in seconds.
     * @return 0 on success, or a negative `errno` if no delivery is active or storage write fails.
     */
    int updateInFlightDelivery(float deliveredUnits, time_t timestamp);

    /**
     * @brief Finalize an in-flight delivery, record it in rolling history and log, and clear the in-flight marker.
     *
     * @param finalDeliveredUnits Final confirmed delivered insulin in Units.
     * @param finalReservoirUnits Remaining reservoir volume in Units after delivery.
     * @param aborted True if delivery was stopped/aborted before completion.
     * @param timestamp UTC wall-clock timestamp in seconds.
     * @param byFault True if a fault ended it, for the history.
     * @return 0 on success, or a negative `errno` if persistence fails.
     */
    int commitDelivery(float finalDeliveredUnits, float finalReservoirUnits, bool aborted, time_t timestamp,
                       bool byFault = false);

    /**
     * @brief Return the 16-bit bolus ID that the log and the phone use for a delivery. Never 0.
     *
     * @param deliveryId ID of a bolus from `getInFlightDelivery()`.
     */
    static constexpr uint16_t bolusId(uint32_t deliveryId)
    {
        return static_cast<uint16_t>(deliveryId & 0xFFFFU);
    }

    /**
     * @brief Save whether the user stopped the therapy.
     *
     * @return 0 on success, negative errno on failure. The saved state is then unchanged.
     */
    int saveTherapyStopped(bool stopped);

    /**
     * @brief Check whether the therapy was stopped at the last save. True if the saved state cannot be read.
     */
    bool isTherapyStopped() const
    {
        return mTherapyStopped;
    }

    /**
     * @brief Check whether the stop is certainly in storage, so not only assumed after a failed read.
     */
    bool isTherapyStopSaved() const
    {
        return mTherapyStopSaved;
    }

    /**
     * @brief Check whether an interrupted in-flight delivery is awaiting brownout reconciliation.
     *
     * @return True if an active in-flight marker was loaded from storage, false otherwise.
     */
    bool hasPendingReconciliation() const
    {
        return mInFlight.active;
    }

    /**
     * @brief Return the current in-flight delivery record.
     *
     * @return Const reference to `InFlightDelivery`.
     */
    const InFlightDelivery &getInFlightDelivery() const
    {
        return mInFlight;
    }

    /**
     * @brief Reconcile an interrupted in-flight delivery after reboot/brownout using Hall-measured reservoir level.
     *
     * Persists history before clearing the in-flight marker and uses deliveryId to prevent double-counting.
     * Never resumes or re-queues the interrupted delivery.
     *
     * @param measuredReservoirUnits Post-reboot Hall-measured reservoir volume in Units.
     * @param now Current UTC wall-clock timestamp in seconds.
     * @return `ReconciliationResult` describing whether reconciliation occurred and the accounted volume.
     */
    ReconciliationResult reconcileAfterReboot(float measuredReservoirUnits, time_t now);

    /**
     * @brief Conservatively reconcile an interrupted in-flight delivery when no trusted Hall reading can be taken.
     *
     * Accounts `max(requestedUnits, reportedDeliveredUnits)` and clears the in-flight marker only after history
     * persistence succeeds, preventing subsequent calibration or retract motion from measuring the old dose.
     *
     * @param now Current UTC wall-clock timestamp in seconds.
     * @return `ReconciliationResult` describing whether reconciliation occurred and the accounted volume.
     */
    ReconciliationResult reconcileConservativelyWithoutMeasurement(time_t now);

    // --- Rolling history queries (used by SafetySupervisor) ---

    /**
     * @brief Compute a conservative delivery sum over retained ledger records within a trailing window for safety
     * checks.
     *
     * Sums retained bolus records with `timestamp >= now - windowSeconds` (conservatively including future-dated
     * records), whole 15-minute basal/overflow buckets whose end (`bucketStart + BASAL_BUCKET_SECONDS`) reaches the
     * cutoff, and any active in-flight delivery whose `timestamp >= cutoff` at
     * `max(requestedUnits, reportedDeliveredUnits)`. Retention is bounded (`MAX_BASAL_BUCKETS` covers up to 8 hours of
     * continuous basal history), so this is not an upper bound for arbitrary windows and must not be used as an exact
     * confirmed dose history.
     *
     * @param now Current UTC wall-clock timestamp in seconds.
     * @param windowSeconds Trailing window duration in seconds (e.g. 3600 for 1 hour).
     * @return Conservative sum of retained records in Units for safety checks, or 0.0f if @p now or @p windowSeconds is
     * `<= 0`.
     */
    float getDeliveredWithinWindow(time_t now, int64_t windowSeconds) const;

    /**
     * @brief Return the lifetime cumulative confirmed delivered insulin in Units.
     *
     * @return Total confirmed delivered insulin in Units.
     */
    float getTotalConfirmedUnits() const
    {
        return mTotalConfirmedUnits;
    }

    /**
     * @brief Return the number of bolus records currently held in the rolling bolus ring buffer.
     *
     * @return Count of stored bolus records (0..`MAX_RECENT_BOLUSES`).
     */
    size_t getRecentBolusCount() const
    {
        return mBolusCount;
    }

    /**
     * @brief Return the number of 15-minute buckets currently held in the rolling basal/overflow ring buffer.
     *
     * @return Count of stored buckets (0..`MAX_BASAL_BUCKETS`).
     */
    size_t getBasalBucketCount() const
    {
        return mBasalBucketCount;
    }

    /**
     * @brief Return the newest wall-clock timestamp among all persisted delivery records.
     *
     * @return Newest delivery timestamp in UTC seconds, or 0 if no deliveries are recorded.
     */
    time_t getNewestDeliveryTimestamp() const;

    // --- Safety limits, basal profile, plunger state ---

    /**
     * @brief Persist updated therapy safety limits to non-volatile storage.
     *
     * @param limits Validated safety limits to save.
     * @return 0 on success, or a negative `errno` on invalid limits or storage failure.
     */
    int saveSafetyLimits(const SafetyLimits &limits);

    /**
     * @brief Return the currently persisted safety limits.
     *
     * @return Const reference to `SafetyLimits`.
     */
    const SafetyLimits &getSafetyLimits() const
    {
        return mLimits;
    }

    /**
     * @brief Persist an updated 24-hour basal profile into the active template.
     *
     * @param profile Validated basal profile to save.
     * @param outCommit Optional durable effects for scheduler and history synchronization.
     * @return 0 on success, or a negative `errno` on invalid profile or storage failure.
     */
    int saveBasalProfile(const BasalProfile &profile, BasalTemplateCommit *outCommit = nullptr);

    /**
     * @brief Persist an updated 24-hour basal profile into one template.
     *
     * @param templateNumber 1-based template number (`1..BasalProfileTemplates::COUNT`).
     * @param profile Validated basal profile to save.
     * @param outCommit Optional durable effects for scheduler and history synchronization.
     * @return 0 on success, or a negative `errno` on invalid input or storage failure.
     */
    int saveBasalTemplate(uint8_t templateNumber, const BasalProfile &profile,
                          BasalTemplateCommit *outCommit = nullptr);

    /**
     * @brief Clamp the selected target if needed and activate it in one shared-blob write.
     *
     * @param templateNumber Configured 1-based template number to activate.
     * @param outCommit Optional durable effects for scheduler and history synchronization.
     * @return 0 on success, `-EINVAL` on invalid input, or a negative storage error without changing activation.
     */
    int activateBasalTemplate(uint8_t templateNumber, BasalTemplateCommit *outCommit = nullptr);

    /**
     * @brief Reset configured, non-active templates after validating the complete request.
     *
     * @param templateMask Bit `(templateNumber - 1)` for each template to reset.
     * @param outCommit Optional durable effects for scheduler and history synchronization.
     * @return 0 on success, `-EINVAL` without collateral changes on invalid input, or a negative storage error.
     */
    int resetBasalTemplates(uint8_t templateMask, BasalTemplateCommit *outCommit = nullptr);

    /**
     * @brief Clamp only the active profile to a reduced limit and retain the RAM clamp if persistence fails.
     *
     * @param maxBasalRateUph New durable maximum basal rate in U/h.
     * @param outCommit Optional committed effects; the history mask stays zero after a failed write.
     * @return 0 on success or when no change is needed, or a negative storage error with the RAM clamp retained.
     */
    int clampActiveBasalTemplateToMaxRate(float maxBasalRateUph, BasalTemplateCommit *outCommit = nullptr);

    /**
     * @brief Retry persistence of a previously failed active-profile clamp.
     *
     * @param outCommit Optional committed effects, including the pending history mask exactly once.
     * @return 0 on success or when nothing is pending, or a negative storage error.
     */
    int flushBasalTemplateChanges(BasalTemplateCommit *outCommit = nullptr);

    /**
     * @brief Check whether an active-profile clamp still needs a successful shared-blob write.
     *
     * @return True while a limit increase or reboot could otherwise restore the older active rate.
     */
    bool hasUnsavedBasalClamp() const
    {
        return mBasalClampUnsavedMask != 0U;
    }

    /**
     * @brief Return the active basal profile from the single template store.
     *
     * @return Const reference to the active `BasalProfile`.
     */
    const BasalProfile &getBasalProfile() const
    {
        return mBasalTemplates.activeProfile();
    }

    /**
     * @brief Return the internal template store. It is not copied into service snapshots.
     *
     * @return Const reference to all template slots and their active selection.
     */
    const BasalProfileTemplates &getBasalTemplates() const
    {
        return mBasalTemplates;
    }

    /**
     * @brief Return the runtime revision used to reject stale template edits.
     *
     * @return Monotonic revision since boot.
     */
    uint32_t getBasalTemplateRevision() const
    {
        return mBasalTemplateRevision;
    }

    /**
     * @brief Persist the current plunger, reservoir, and motor electrical phase state.
     *
     * @param state Plunger state snapshot to save.
     * @return 0 on success, or a negative `errno` on invalid phase or storage failure.
     */
    int savePlungerState(const PlungerState &state);

    /**
     * @brief Return the currently persisted plunger state.
     *
     * @return Const reference to `PlungerState`.
     */
    const PlungerState &getPlungerState() const
    {
        return mPlungerState;
    }

    /**
     * @brief Persist the latched Class C fault lockout bitmask (`FaultLockoutFlags::PERSISTED_MASK`).
     *
     * @param faultMask Bitmask of persisted fault lockouts (`OCCLUSION`, `HARDWARE`, `RESERVOIR_EMPTY`).
     * @return 0 on success, or a negative `errno` on invalid bits or storage failure.
     */
    int saveLatchedFaults(uint8_t faultMask);

    /**
     * @brief Return the currently persisted Class C fault lockout bitmask.
     *
     * @return Bitmask of persisted fault lockouts.
     */
    uint8_t getLatchedFaults() const
    {
        return mLatchedFaultMask;
    }

    // --- Append-only delivery/alarm/fault ring log ---

    /**
     * @brief Append a monotonic sequence-numbered entry to the persistent event ring log.
     *
     * @param type Event category (`LedgerEventType`).
     * @param units Associated insulin amount in Units (or 0.0f if not applicable).
     * @param code Event-specific reason or fault code.
     * @param timestamp UTC wall-clock timestamp in seconds.
     * @param detail More about the event, see `LedgerLogEntry`.
     * @return 0 on success, or a negative `errno` if storage persistence fails.
     */
    int appendLog(LedgerEventType type, float units, uint16_t code, time_t timestamp, uint32_t detail = 0U);

    /**
     * @brief Return the number of entries currently retained in the logical event ring log (`0..MAX_LOG_ENTRIES`).
     *
     * @return Retained entry count (`0..MAX_LOG_ENTRIES`).
     */
    size_t getLogCount() const
    {
        return (mPhysicalLogCount < MAX_LOG_ENTRIES) ? mPhysicalLogCount : MAX_LOG_ENTRIES;
    }

    /**
     * @brief Make sure that the log in RAM is the same as in flash, before entries leave the pump.
     *
     * @details Otherwise entries could be missing, or a restart could use their sequence numbers again. Tries once more
     * to load or save what failed before.
     * @return False if pages could not be read or the newest entries are not saved.
     */
    bool ensureLogComplete();

    /**
     * @brief Return the next monotonic sequence number that will be assigned to a log entry.
     *
     * @return Next log sequence number.
     */
    uint32_t getNextLogSequence() const
    {
        return mNextSequence;
    }

    /**
     * @brief Retrieve an event log entry ordered from oldest (index 0) to newest.
     *
     * @param indexFromOldest Zero-based index from the oldest retained entry.
     * @param outEntry Output parameter populated with the requested `LedgerLogEntry`.
     * @return True if @p indexFromOldest is in range, false otherwise.
     */
    bool getLogEntry(size_t indexFromOldest, LedgerLogEntry &outEntry) const;

    /**
     * @brief Read a page of surviving log entries starting at or after @p minSequence (for BLE IDS RACP export).
     *
     * Traverses surviving pages in ascending sequence order, preserving sequence numbers across any missing page gaps.
     *
     * @param minSequence Inclusive minimum monotonic sequence number to start reading from.
     * @param outEntries Destination array for returned log entries.
     * @param maxEntries Capacity of @p outEntries.
     * @param outCount Output parameter receiving the number of entries written to @p outEntries.
     * @param outGapDetected Optional output flag set to true if a sequence gap was crossed during the read.
     * @return True if arguments are valid (even if 0 entries match), false on invalid pointers or read error.
     */
    bool readLogPageBySequence(uint32_t minSequence, LedgerLogEntry *outEntries, size_t maxEntries, size_t &outCount,
                               bool *outGapDetected = nullptr) const;

    /**
     * @brief Flush any completed local day's bolus and basal subtotals into one `DAILY_TOTAL` log entry.
     *
     * @details Does nothing while the clock is not trusted or no time zone is set: the date can be wrong then.
     *
     * @param now Current UTC wall-clock timestamp in seconds.
     * @return 0 on success (or if still on the same local day), or a negative `errno` on persistence failure.
     */
    int checkDailyRollover(time_t now);

    /**
     * @brief Tell whether the date can be used to close a day. Insulin keeps counting for the running day.
     *
     * @param trusted False while a clock jump waits for the user or the clock is not set.
     */
    void setClockTrusted(bool trusted)
    {
        mClockTrusted = trusted;
    }

    /**
     * @brief Continue the running daily total on today's date after the clock was corrected backward.
     *
     * @param now Trusted UTC wall-clock timestamp in seconds.
     */
    void restartDayAfterClockCorrection(time_t now);

    /**
     * @brief Return the insulin delivered since local midnight.
     *
     * @return Bolus and basal subtotals in Units. Call `checkDailyRollover()` first.
     */
    InsulinTotals getDailyTotals() const
    {
        return InsulinTotals{mDailyBolusUnits, mDailyBasalUnits};
    }

    /**
     * @brief Check whether today's totals are complete.
     *
     * @return False if the history could not be read, and until the next local midnight after it was reset.
     */
    bool isDailyTotalValid() const
    {
        return isDeliveredTotalValid() && !mDayIncomplete;
    }

    /**
     * @brief Check whether the delivered totals were loaded.
     *
     * @return False while the history could not be read.
     */
    bool isDeliveredTotalValid() const;

    /**
     * @brief Return the insulin delivered since this counter was introduced or the history was reset.
     *
     * @return Bolus and basal totals in Units.
     */
    InsulinTotals getDeliveredTotals() const
    {
        return InsulinTotals{static_cast<float>(mDeliveredBolusUnits), static_cast<float>(mDeliveredBasalUnits)};
    }

    /**
     * @brief Return the time zone in use.
     *
     * @return Setting. `NOT_SET` if none was stored, it is damaged, or its place is no longer in the list.
     */
    const TimeZoneSetting &getTimeZoneSetting() const
    {
        return mTimeZone;
    }

    /**
     * @brief Return the newest persisted `TBR_STARTED`/`TBR_CHANGED` entry if no later `TBR_ENDED` exists.
     *
     * @return The unclosed TBR entry, or `std::nullopt` when no TBR was left open across restart.
     */
    std::optional<LedgerLogEntry> latestUnclosedTbr() const;

    /**
     * @brief Use and persist a time zone.
     *
     * @param setting New setting.
     * @return 0 on success, or a negative `errno` if it is not valid or could not be saved. Nothing changes then.
     */
    int setTimeZoneSetting(const TimeZoneSetting &setting);

private:
    static constexpr size_t SCRATCH_BUFFER_BYTES = 2048U;

    struct LogPageMeta
    {
        uint32_t firstSequence{0U};
        uint32_t nextSequence{0U};
        uint32_t pageOrder{0U};
        uint16_t count{0U};
        bool valid{false};
    };

    enum class BlobStatus : uint8_t
    {
        OK = 0U,
        NOT_FOUND = 1U,
        CORRUPT = 2U,
        READ_FAILED = 3U ///< Can be temporary: the data in storage may still be intact.
    };

    int persistHistory();
    int persistActiveLogPage();
    int prepareLogPage(size_t entryCount);
    void stageLogEntry(LedgerLogEntry entry);
    int persistInFlight();
    int loadAllState();
    BlobStatus loadLimits();
    BlobStatus loadBasal();
    BlobStatus loadPlunger();
    BlobStatus loadInFlight();
    BlobStatus loadFaults();
    BlobStatus loadMissedShift();
    BlobStatus readHistory();
    BlobStatus loadHistory();
    BlobStatus finalizeLoadedHistory(BlobStatus shiftStatus, BlobStatus historyStatus);
    void loadTimeZone();
    void loadTherapyStopped();
    void resetLogPageState();
    void loadLogSequenceFloor();
    int persistLogSequenceFloor(uint32_t nextSequence);
    void loadLogPages();
    int recoverLimits(bool &limitsWereReset);
    int recoverBasal();
    int recoverPlunger();
    int recoverInFlight();
    int recoverHistory(time_t now);
    int recoverLogPages();
    int recoverFaults();
    void clampBasalToLimitsIfNeeded();
    int commitBasalTemplates(const BasalProfileTemplates &updated, uint8_t modifiedMask, bool retainClampOnFailure,
                             BasalTemplateCommit *outCommit);
    int persistBasalRecord(const BasalProfileTemplates &templates, uint8_t historyMask, uint32_t firstSequence);
    int persistBasalHistoryProgress(uint8_t historyMask, uint32_t firstSequence);
    int flushBasalProfileGroup(uint8_t templateNumber, time_t now);
    int appendBasalProfileGroup(uint8_t templateNumber, time_t now);
    int storeMissedShift(int64_t totalSec);
    int rememberShift(int64_t deltaSec);
    int applyMissedShift();
    bool moveHistory(int64_t deltaSec, int64_t latestSec);
    void keepNextDeliveryIdAfterInFlight();
    void collectOrderedLogPages(std::array<uint8_t, LOG_PAGE_COUNT> &outOrder, size_t &outPageCount) const;
    bool readLogEntryFromPage(uint8_t pageIdx, size_t offset, LedgerLogEntry &outEntry) const;
    bool loadPageIntoReadCache(uint8_t pageIdx) const;
    void recordConfirmedDelivery(DeliveryKind kind, float units, time_t timestamp);
    void recordBasalBucket(float units, int64_t timestampSec);

    IStorage &mStorage;

    SafetyLimits mLimits{};
    BasalProfileTemplates mBasalTemplates{};
    PlungerState mPlungerState{};
    InFlightDelivery mInFlight{};

    std::array<DeliveryRecord, MAX_RECENT_BOLUSES> mRecentBoluses{};
    size_t mBolusHead{0U};
    size_t mBolusCount{0U};

    std::array<BasalBucket, MAX_BASAL_BUCKETS> mBasalBuckets{};
    size_t mBasalBucketHead{0U};
    size_t mBasalBucketCount{0U};

    uint32_t mNextDeliveryId{1U};
    uint32_t mLastCommittedDeliveryId{0U};
    uint32_t mPersistedCommittedDeliveryId{0U};
    float mTotalConfirmedUnits{0.0f};
    int32_t mCurrentLocalDay{-1};
    float mDailyBolusUnits{0.0f};
    float mDailyBasalUnits{0.0f};
    double mDeliveredBolusUnits{0.0};
    double mDeliveredBasalUnits{0.0};
    TimeZoneSetting mTimeZone{};
    bool mBasalProfileClampedOnInit{false};
    uint32_t mBasalHistorySequence{0U};
    uint8_t mBasalHistoryMask{0U};
    uint8_t mBasalClampUnsavedMask{0U};
    uint32_t mBasalTemplateRevision{0U};
    bool mStorageInitFailed{false};
    int64_t mMissedShiftSec{0};  ///< Total of the clock corrections in flash that the history missed.
    int64_t mAppliedShiftSec{0}; ///< Part of that total that the history already contains.
    int64_t mUnsavedShiftSec{0}; ///< Missed corrections that are not in flash.
    bool mAppliedShiftDamaged{false};
    bool mMissedShiftLoaded{false}; ///< The total was read, or there is none.
    bool mMissedShiftStored{false}; ///< There is a total in flash.
    bool mClockConfirmationMissed{false};
    bool mTherapyStopped{false};
    bool mTherapyStopSaved{false};
    bool mClockTrusted{true};
    bool mDayIncomplete{false};             ///< Insulin given earlier today was lost with the history.
    bool mDayDateTimeChanged{false};        ///< Wall clock was shifted during the current local day.
    bool mDayDateTimeChangedUnsaved{false}; ///< Warning was latched in RAM and not yet persisted in HISTORY.
    uint8_t mCorruptKeysMask{0U};
    uint8_t mLatchedFaultMask{FaultLockoutFlags::NONE};

    std::array<LogPageMeta, LOG_PAGE_COUNT> mLogPageMeta{};
    std::array<bool, LOG_PAGE_COUNT> mCorruptLogPages{};
    std::array<LedgerLogEntry, LOG_PAGE_ENTRIES> mActiveLogPage{};
    mutable std::array<LedgerLogEntry, LOG_PAGE_ENTRIES> mReadCachePage{};
    mutable uint8_t mReadCachePageIdx{static_cast<uint8_t>(LOG_PAGE_COUNT)};
    uint8_t mActiveLogPageIdx{0U};
    uint16_t mActiveLogPageCount{0U};
    size_t mPhysicalLogCount{0U};
    uint32_t mNextSequence{1U};
    uint32_t mNextPageOrder{1U};
    uint32_t mPersistedSeqFloor{0U};
    bool mSeqFloorCorrupt{false};
    bool mLogReadFailed{false};
    bool mLogLoadIncomplete{false};
    bool mLogPagesCorrupt{false};
    bool mLogUnsaved{false}; ///< The active page in RAM is newer than the one in flash.

    // Member scratch buffer keeps all NVS serialization off thread stacks (ESP32-S3 safe)
    alignas(8) mutable uint8_t mScratch[SCRATCH_BUFFER_BYTES]{};
};

#endif // DELIVERY_LEDGER_H
