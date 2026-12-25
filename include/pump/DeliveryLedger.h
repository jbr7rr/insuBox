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
    BROWNOUT_RECONCILED = 8U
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

struct InFlightDelivery
{
    bool active{false};
    DeliveryKind kind{DeliveryKind::BOLUS};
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
    float requestedUnits{0.0f};
    float reconciledUnits{0.0f};
    bool discrepancyDetected{false};
};

class DeliveryLedger
{
public:
    static constexpr size_t MAX_RECENT_DELIVERIES = 64U;
    static constexpr size_t MAX_LOG_ENTRIES = 64U;
    static constexpr uint8_t MAX_MOTOR_PHASE = 3U;

    explicit DeliveryLedger(IStorage &storage);

    /**
     * @brief Initialize storage and load persisted ledger state.
     * @return 0 on success, negative errno on fatal storage init failure.
     */
    int init();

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
     * Never resumes or re-queues the interrupted delivery (zero silent double-delivery).
     */
    ReconciliationResult reconcileAfterReboot(float measuredReservoirUnits, time_t now);

    // --- Rolling history queries (used by SafetySupervisor) ---
    float getDeliveredWithinWindow(time_t now, int64_t windowSeconds) const;
    float getLinearIob(time_t now, uint16_t insulinActionMinutes) const;
    float getTotalConfirmedUnits() const
    {
        return mTotalConfirmedUnits;
    }
    size_t getRecentDeliveryCount() const
    {
        return mRecentCount;
    }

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
    int persistHistory();
    int persistLog();
    int persistInFlight();
    void loadAllState();
    void recordConfirmedDelivery(DeliveryKind kind, float units, time_t timestamp);

    IStorage &mStorage;

    SafetyLimits mLimits{};
    BasalProfile mBasalProfile{};
    PlungerState mPlungerState{};
    InFlightDelivery mInFlight{};

    std::array<DeliveryRecord, MAX_RECENT_DELIVERIES> mRecentDeliveries{};
    size_t mRecentHead{0U};
    size_t mRecentCount{0U};
    float mTotalConfirmedUnits{0.0f};

    std::array<LedgerLogEntry, MAX_LOG_ENTRIES> mLogRing{};
    size_t mLogHead{0U};
    size_t mLogCount{0U};
    uint32_t mNextSequence{1U};
};

#endif // DELIVERY_LEDGER_H
