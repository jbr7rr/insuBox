#ifndef DELIVERY_LEDGER_H
#define DELIVERY_LEDGER_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <pump/IStorage.h>
#include <pump/SafetyTypes.h>

enum class LedgerEventType : uint8_t
{
    BOLUS_DELIVERED = 1U,
    BASAL_DELIVERED = 2U,
    BOLUS_ABORTED = 3U,
    PRIME = 4U,
    RETRACT = 5U,
    ALARM = 6U,
    FAULT = 7U,
    BROWNOUT_RECONCILED = 8U,
    BASAL_MISSED = 9U
};

struct LedgerLogEntry
{
    uint32_t sequence{0U};
    int64_t timestamp{0};
    float units{0.0f};
    uint16_t code{0U};
    LedgerEventType type{LedgerEventType::BOLUS_DELIVERED};
};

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
    uint32_t deliveryId{0U};
    float requestedUnits{0.0f};
    float reportedDeliveredUnits{0.0f};
    float startReservoirUnits{0.0f};
    int64_t timestamp{0};
};

struct PlungerState
{
    float reservoirUnits{0.0f};
    bool reservoirKnown{false};
    bool primed{false};
    bool reservoirAttached{false};
    uint8_t motorPhase{0U}; // 2-bit DRV8426E electrical phase (0..3)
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
    static constexpr size_t MAX_LOG_ENTRIES = 64U;
    static constexpr uint8_t MAX_MOTOR_PHASE = 3U;

    explicit DeliveryLedger(IStorage &storage);

    /**
     * @brief Initialize storage and load persisted ledger state.
     * @return 0 on success (including clean first boot with -ENOENT keys), negative errno on storage or corruption
     * error.
     */
    int init();

    /**
     * @brief Explicit user-confirmed reset after a fatal storage/corruption lockout.
     *
     * Resets only keys that failed to load (preserving valid limits, basal profile, and event log) and marks the
     * plunger unprimed so the user must re-verify before delivery.
     */
    int resetCorruptedState(time_t now);

    /**
     * @brief Shift all stored delivery timestamps by @p deltaSec (e.g., on acknowledged runtime clock jump) and
     * persist so each delivery retains its real age for the hourly cap.
     */
    int shiftDeliveryTimestamps(int64_t deltaSec, time_t now);

    /**
     * @brief Clamp any future-dated delivery timestamps down to @p now (used on post-reboot clock acknowledgment when
     * uptime cannot determine real age) and persist.
     */
    int clampFutureDeliveryTimestamps(time_t now);

    bool wasBasalProfileClampedOnInit() const
    {
        return mBasalProfileClampedOnInit;
    }

    // --- Delivery lifecycle & brownout reconciliation ---
    int beginDelivery(DeliveryKind kind, float requestedUnits, float startReservoirUnits, time_t timestamp);
    int updateInFlightDelivery(float deliveredUnits, time_t timestamp);
    int commitDelivery(float finalDeliveredUnits, float finalReservoirUnits, bool aborted, time_t timestamp);

    bool hasPendingReconciliation() const
    {
        return mInFlight.active;
    }
    const InFlightDelivery &getInFlightDelivery() const
    {
        return mInFlight;
    }

    /**
     * @brief Reconcile an interrupted in-flight delivery after reboot/brownout using Hall-measured reservoir level.
     *
     * Persists history before clearing the in-flight marker and uses deliveryId to prevent double-counting.
     * Never resumes or re-queues the interrupted delivery.
     */
    ReconciliationResult reconcileAfterReboot(float measuredReservoirUnits, time_t now);

    // --- Rolling history queries (used by SafetySupervisor) ---
    float getDeliveredWithinWindow(time_t now, int64_t windowSeconds) const;
    float getTotalConfirmedUnits() const
    {
        return mTotalConfirmedUnits;
    }
    size_t getRecentBolusCount() const
    {
        return mBolusCount;
    }
    size_t getBasalBucketCount() const
    {
        return mBasalBucketCount;
    }
    time_t getNewestDeliveryTimestamp() const;

    // --- Safety limits, basal profile, plunger state, calibration LUT ---
    int saveSafetyLimits(const SafetyLimits &limits);
    const SafetyLimits &getSafetyLimits() const
    {
        return mLimits;
    }

    int saveBasalProfile(const BasalProfile &profile);
    const BasalProfile &getBasalProfile() const
    {
        return mBasalProfile;
    }

    int savePlungerState(const PlungerState &state);
    const PlungerState &getPlungerState() const
    {
        return mPlungerState;
    }

    int saveCalibrationLut(const void *data, size_t len);
    int loadCalibrationLut(void *data, size_t maxLen, size_t &actualLen);

    // --- Append-only delivery/alarm/fault ring log ---
    int appendLog(LedgerEventType type, float units, uint16_t code, time_t timestamp);
    size_t getLogCount() const
    {
        return mLogCount;
    }
    uint32_t getNextLogSequence() const
    {
        return mNextSequence;
    }
    bool getLogEntry(size_t indexFromOldest, LedgerLogEntry &outEntry) const;

private:
    static constexpr size_t SCRATCH_BUFFER_BYTES = 2048U;

    int persistHistory();
    int persistLog();
    int persistInFlight();
    int loadAllState();
    bool loadHistoryAndLog();
    void recordConfirmedDelivery(DeliveryKind kind, float units, time_t timestamp);
    void recordBasalBucket(float units, int64_t timestampSec);

    IStorage &mStorage;

    SafetyLimits mLimits{};
    BasalProfile mBasalProfile{};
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
    bool mBasalProfileClampedOnInit{false};
    bool mStorageInitFailed{false};
    uint8_t mCorruptKeysMask{0U};

    std::array<LedgerLogEntry, MAX_LOG_ENTRIES> mLogRing{};
    size_t mLogHead{0U};
    size_t mLogCount{0U};
    uint32_t mNextSequence{1U};

    // Member scratch buffer keeps all NVS serialization off thread stacks (ESP32-S3 safe)
    alignas(8) uint8_t mScratch[SCRATCH_BUFFER_BYTES]{};
};

#endif // DELIVERY_LEDGER_H
