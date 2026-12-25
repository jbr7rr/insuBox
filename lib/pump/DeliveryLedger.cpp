#include <pump/DeliveryLedger.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>

#define LOG_LEVEL LOG_LEVEL_WRN
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_delivery_ledger);

namespace
{
    constexpr uint32_t LEDGER_MAGIC = 0x49424C32U; // "IBL2"
    constexpr uint16_t LEDGER_VERSION_V2 = 2U;
    constexpr uint16_t LEDGER_VERSION = 3U; // Bump whenever any persisted struct layout changes
    constexpr float HALL_DISCREPANCY_TOLERANCE_U = 0.05f;

    struct SafetyLimitsV2
    {
        float maxSingleBolusUnits;
        float maxBasalRateUph;
        float maxHourlyDeliveryUnits;
        float maxIobUnits;
        uint16_t insulinActionTimeMinutes;
        int64_t maxClockJumpSec;
    };

    constexpr char KEY_LIMITS[] = "limits";
    constexpr char KEY_BASAL[] = "basal";
    constexpr char KEY_PLUNGER[] = "plunger";
    constexpr char KEY_INFLIGHT[] = "inflt";
    constexpr char KEY_HISTORY[] = "hist";
    constexpr char KEY_LOG[] = "log";
    constexpr char KEY_CAL_LUT[] = "calLut";

    enum class BlobStatus : uint8_t
    {
        OK = 0U,
        NOT_FOUND = 1U,
        ERROR = 2U
    };

    template <typename T> struct VersionedBlob
    {
        uint32_t magic;
        uint16_t version;
        uint16_t reserved;
        T payload;
    };

    struct HistoryBlob
    {
        float totalConfirmedUnits;
        uint32_t nextDeliveryId;
        uint32_t lastCommittedDeliveryId;
        uint16_t bolusHead;
        uint16_t bolusCount;
        uint16_t basalHead;
        uint16_t basalCount;
        std::array<DeliveryRecord, DeliveryLedger::MAX_RECENT_BOLUSES> boluses;
        std::array<BasalBucket, DeliveryLedger::MAX_BASAL_BUCKETS> basalBuckets;
    };

    struct LogBlob
    {
        uint32_t nextSequence;
        uint16_t head;
        uint16_t count;
        std::array<LedgerLogEntry, DeliveryLedger::MAX_LOG_ENTRIES> entries;
    };

    static_assert(sizeof(VersionedBlob<SafetyLimits>) <= 2048U, "SafetyLimits exceeds scratch");
    static_assert(sizeof(VersionedBlob<BasalProfile>) <= 2048U, "BasalProfile exceeds scratch");
    static_assert(sizeof(VersionedBlob<PlungerState>) <= 2048U, "PlungerState exceeds scratch");
    static_assert(sizeof(VersionedBlob<InFlightDelivery>) <= 2048U, "InFlight exceeds scratch");
    static_assert(sizeof(VersionedBlob<HistoryBlob>) <= 2048U, "HistoryBlob exceeds scratch");
    static_assert(sizeof(VersionedBlob<LogBlob>) <= 2048U, "LogBlob exceeds scratch");
    static_assert(2048U <= IStorage::MAX_BLOB_BYTES, "Scratch exceeds NVS sector limit");

    template <typename T>
    int writeVersionedToScratch(IStorage &storage, uint8_t *scratch, size_t scratchSize, const char *key,
                                const T &payload)
    {
        if (key == nullptr || key[0] == '\0' || scratch == nullptr || sizeof(VersionedBlob<T>) > scratchSize)
        {
            return -EINVAL;
        }
        auto *blob = reinterpret_cast<VersionedBlob<T> *>(scratch);
        blob->magic = LEDGER_MAGIC;
        blob->version = LEDGER_VERSION;
        blob->reserved = 0U;
        blob->payload = payload;
        return storage.write(key, blob, sizeof(VersionedBlob<T>));
    }

    template <typename T>
    BlobStatus readVersionedFromScratch(IStorage &storage, uint8_t *scratch, size_t scratchSize, const char *key,
                                        T &outPayload)
    {
        if (key == nullptr || key[0] == '\0' || scratch == nullptr || sizeof(VersionedBlob<T>) > scratchSize)
        {
            return BlobStatus::ERROR;
        }
        auto *blob = reinterpret_cast<VersionedBlob<T> *>(scratch);
        size_t actualLen = 0U;
        const int rc = storage.read(key, blob, sizeof(VersionedBlob<T>), actualLen);
        if (rc == -ENOENT)
        {
            return BlobStatus::NOT_FOUND;
        }
        if (rc != 0 || actualLen != sizeof(VersionedBlob<T>))
        {
            LOG_ERR("Storage read failed for key %s (rc=%d len=%zu)", key, rc, actualLen);
            return BlobStatus::ERROR;
        }
        if (blob->magic != LEDGER_MAGIC || (blob->version != LEDGER_VERSION && blob->version != LEDGER_VERSION_V2))
        {
            LOG_ERR("Corrupted or incompatible blob for key %s (version=%u)", key,
                    static_cast<unsigned>(blob->version));
            return BlobStatus::ERROR;
        }
        outPayload = blob->payload;
        return BlobStatus::OK;
    }

    BlobStatus readSafetyLimitsWithMigration(IStorage &storage, uint8_t *scratch, size_t scratchSize,
                                             SafetyLimits &outLimits, bool &migrated)
    {
        migrated = false;
        size_t actualLen = 0U;
        const int rc = storage.read(KEY_LIMITS, scratch, scratchSize, actualLen);
        if (rc == -ENOENT)
        {
            return BlobStatus::NOT_FOUND;
        }
        if (rc != 0 || actualLen < sizeof(uint32_t) + sizeof(uint16_t) * 2U)
        {
            LOG_ERR("Storage read failed for key %s (rc=%d len=%zu)", KEY_LIMITS, rc, actualLen);
            return BlobStatus::ERROR;
        }

        const auto *v3 = reinterpret_cast<const VersionedBlob<SafetyLimits> *>(scratch);
        if (v3->magic != LEDGER_MAGIC)
        {
            LOG_ERR("Corrupted magic for key %s", KEY_LIMITS);
            return BlobStatus::ERROR;
        }

        if (v3->version == LEDGER_VERSION && actualLen == sizeof(VersionedBlob<SafetyLimits>))
        {
            outLimits = v3->payload;
            return BlobStatus::OK;
        }

        if (v3->version == LEDGER_VERSION_V2 && actualLen == sizeof(VersionedBlob<SafetyLimitsV2>))
        {
            const auto *v2 = reinterpret_cast<const VersionedBlob<SafetyLimitsV2> *>(scratch);
            outLimits = SafetyLimits{};
            outLimits.maxSingleBolusUnits = v2->payload.maxSingleBolusUnits;
            outLimits.maxBasalRateUph = v2->payload.maxBasalRateUph;
            outLimits.maxHourlyDeliveryUnits = v2->payload.maxHourlyDeliveryUnits;
            outLimits.maxClockJumpSec = v2->payload.maxClockJumpSec;
            migrated = true;
            return BlobStatus::OK;
        }

        LOG_ERR("Incompatible SafetyLimits blob (version=%u len=%zu)", static_cast<unsigned>(v3->version), actualLen);
        return BlobStatus::ERROR;
    }
} // namespace

DeliveryLedger::DeliveryLedger(IStorage &storage) : mStorage(storage)
{
    mBasalProfile.segmentCount = 1U;
    mBasalProfile.segments[0] = BasalSegment{0U, 0.0f};
}

int DeliveryLedger::init()
{
    const int rc = mStorage.init();
    if (rc != 0)
    {
        LOG_ERR("DeliveryLedger storage init failed: %d", rc);
        return rc;
    }

    return loadAllState();
}

int DeliveryLedger::loadAllState()
{
    bool hadError = false;
    mBasalProfileClampedOnInit = false;

    SafetyLimits loadedLimits{};
    bool migratedLimits = false;
    const BlobStatus limStatus =
        readSafetyLimitsWithMigration(mStorage, mScratch, sizeof(mScratch), loadedLimits, migratedLimits);
    if (limStatus == BlobStatus::OK && loadedLimits.isValid())
    {
        mLimits = loadedLimits;
        if (migratedLimits)
        {
            LOG_WRN("Migrated SafetyLimits from schema v2 to v%u", static_cast<unsigned>(LEDGER_VERSION));
            (void)writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), KEY_LIMITS, mLimits);
        }
    }
    else if (limStatus != BlobStatus::NOT_FOUND)
    {
        hadError = true;
    }

    BasalProfile loadedBasal{};
    const BlobStatus basalStatus =
        readVersionedFromScratch(mStorage, mScratch, sizeof(mScratch), KEY_BASAL, loadedBasal);
    if (basalStatus == BlobStatus::OK && loadedBasal.isValid(mLimits.maxBasalRateUph))
    {
        mBasalProfile = loadedBasal;
    }
    else if (basalStatus == BlobStatus::OK && loadedBasal.isValid(SafetyLimits::HARD_MAX_BASAL_RATE_UPH))
    {
        LOG_WRN("Stored basal profile exceeds maxBasalRateUph (%.2f); clamping at boot",
                static_cast<double>(mLimits.maxBasalRateUph));
        for (uint8_t i = 0U; i < loadedBasal.segmentCount; ++i)
        {
            loadedBasal.segments[i].rateUph = std::min(loadedBasal.segments[i].rateUph, mLimits.maxBasalRateUph);
        }
        mBasalProfile = loadedBasal;
        mBasalProfileClampedOnInit = true;
        (void)writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), KEY_BASAL, mBasalProfile);
    }
    else if (basalStatus != BlobStatus::NOT_FOUND)
    {
        hadError = true;
    }

    PlungerState loadedPlunger{};
    const BlobStatus plungerStatus =
        readVersionedFromScratch(mStorage, mScratch, sizeof(mScratch), KEY_PLUNGER, loadedPlunger);
    if (plungerStatus == BlobStatus::OK && std::isfinite(loadedPlunger.reservoirUnits) &&
        loadedPlunger.reservoirUnits >= 0.0f && loadedPlunger.motorPhase <= MAX_MOTOR_PHASE)
    {
        mPlungerState = loadedPlunger;
    }
    else if (plungerStatus != BlobStatus::NOT_FOUND)
    {
        hadError = true;
    }

    InFlightDelivery loadedInFlight{};
    const BlobStatus inFlightStatus =
        readVersionedFromScratch(mStorage, mScratch, sizeof(mScratch), KEY_INFLIGHT, loadedInFlight);
    if (inFlightStatus == BlobStatus::OK && std::isfinite(loadedInFlight.requestedUnits) &&
        std::isfinite(loadedInFlight.reportedDeliveredUnits) && std::isfinite(loadedInFlight.startReservoirUnits))
    {
        mInFlight = loadedInFlight;
    }
    else if (inFlightStatus != BlobStatus::NOT_FOUND)
    {
        hadError = true;
    }

    if (loadHistoryAndLog())
    {
        hadError = true;
    }

    if (mInFlight.active && mInFlight.deliveryId >= mNextDeliveryId)
    {
        mNextDeliveryId = mInFlight.deliveryId + 1U;
    }

    return hadError ? -EIO : 0;
}

bool DeliveryLedger::loadHistoryAndLog()
{
    bool hadError = false;

    size_t histLen = 0U;
    auto *histBlob = reinterpret_cast<VersionedBlob<HistoryBlob> *>(mScratch);
    const int histRc = mStorage.read(KEY_HISTORY, histBlob, sizeof(VersionedBlob<HistoryBlob>), histLen);
    if (histRc == 0)
    {
        const HistoryBlob &h = histBlob->payload;
        if (histLen == sizeof(VersionedBlob<HistoryBlob>) && histBlob->magic == LEDGER_MAGIC &&
            (histBlob->version == LEDGER_VERSION || histBlob->version == LEDGER_VERSION_V2) &&
            h.bolusCount <= MAX_RECENT_BOLUSES && h.bolusHead < MAX_RECENT_BOLUSES &&
            h.basalCount <= MAX_BASAL_BUCKETS && h.basalHead < MAX_BASAL_BUCKETS &&
            std::isfinite(h.totalConfirmedUnits) && h.totalConfirmedUnits >= 0.0f && h.nextDeliveryId >= 1U)
        {
            mTotalConfirmedUnits = h.totalConfirmedUnits;
            mNextDeliveryId = h.nextDeliveryId;
            mLastCommittedDeliveryId = h.lastCommittedDeliveryId;
            mPersistedCommittedDeliveryId = h.lastCommittedDeliveryId;
            mBolusHead = h.bolusHead;
            mBolusCount = h.bolusCount;
            mRecentBoluses = h.boluses;
            mBasalBucketHead = h.basalHead;
            mBasalBucketCount = h.basalCount;
            mBasalBuckets = h.basalBuckets;
        }
        else
        {
            LOG_ERR("Corrupted history blob in storage");
            hadError = true;
        }
    }
    else if (histRc != -ENOENT)
    {
        LOG_ERR("Failed reading history blob: %d", histRc);
        hadError = true;
    }

    size_t logLen = 0U;
    auto *logBlob = reinterpret_cast<VersionedBlob<LogBlob> *>(mScratch);
    const int logRc = mStorage.read(KEY_LOG, logBlob, sizeof(VersionedBlob<LogBlob>), logLen);
    if (logRc == 0)
    {
        const LogBlob &l = logBlob->payload;
        if (logLen == sizeof(VersionedBlob<LogBlob>) && logBlob->magic == LEDGER_MAGIC &&
            (logBlob->version == LEDGER_VERSION || logBlob->version == LEDGER_VERSION_V2) &&
            l.count <= MAX_LOG_ENTRIES && l.head < MAX_LOG_ENTRIES && l.nextSequence >= 1U)
        {
            mNextSequence = l.nextSequence;
            mLogHead = l.head;
            mLogCount = l.count;
            mLogRing = l.entries;
        }
        else
        {
            // Event log is diagnostic/audit only: reset cleanly instead of latching permanent lockout
            LOG_WRN("Corrupted log blob in storage; resetting event log");
            mNextSequence = 1U;
            mLogHead = 0U;
            mLogCount = 0U;
            mLogRing = {};
            (void)persistLog();
        }
    }
    else if (logRc != -ENOENT)
    {
        LOG_WRN("Failed reading log blob (%d); resetting event log", logRc);
        mNextSequence = 1U;
        mLogHead = 0U;
        mLogCount = 0U;
        mLogRing = {};
        (void)persistLog();
    }

    return hadError;
}

int DeliveryLedger::resetCorruptedState(time_t now)
{
    mLimits = SafetyLimits{};
    mBasalProfile = BasalProfile{};
    mBasalProfile.segmentCount = 1U;
    mBasalProfile.segments[0] = BasalSegment{0U, 0.0f};
    mPlungerState = PlungerState{};
    mInFlight = InFlightDelivery{};

    mRecentBoluses = {};
    mBolusHead = 0U;
    mBolusCount = 0U;
    mBasalBuckets = {};
    mBasalBucketHead = 0U;
    mBasalBucketCount = 0U;
    mNextDeliveryId = 1U;
    mLastCommittedDeliveryId = 0U;
    mPersistedCommittedDeliveryId = 0U;
    mTotalConfirmedUnits = 0.0f;
    mBasalProfileClampedOnInit = false;

    mLogRing = {};
    mLogHead = 0U;
    mLogCount = 0U;
    mNextSequence = 1U;

    // Conservative post-reset safety guard: assume max hourly delivery was just given
    if (now > 0)
    {
        recordConfirmedDelivery(DeliveryKind::BOLUS, mLimits.maxHourlyDeliveryUnits, now);
    }

    const int limRc = writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), KEY_LIMITS, mLimits);
    const int basalRc = writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), KEY_BASAL, mBasalProfile);
    const int plungerRc = writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), KEY_PLUNGER, mPlungerState);
    const int infltRc = persistInFlight();
    const int histRc = persistHistory();
    (void)appendLog(LedgerEventType::FAULT, 0.0f, 1U, (now > 0) ? now : 0);

    if (limRc != 0)
    {
        return limRc;
    }
    if (basalRc != 0)
    {
        return basalRc;
    }
    if (plungerRc != 0)
    {
        return plungerRc;
    }
    if (infltRc != 0)
    {
        return infltRc;
    }
    return histRc;
}

int DeliveryLedger::beginDelivery(DeliveryKind kind, float requestedUnits, float startReservoirUnits, time_t timestamp)
{
    if (!std::isfinite(requestedUnits) || requestedUnits <= 0.0f || !std::isfinite(startReservoirUnits) ||
        startReservoirUnits < 0.0f)
    {
        LOG_ERR("Invalid beginDelivery parameters");
        return -EINVAL;
    }
    if (timestamp <= 0 || mInFlight.active)
    {
        LOG_ERR("Cannot begin delivery (ts=%lld active=%d)", static_cast<long long>(timestamp), mInFlight.active);
        return -EBUSY;
    }

    mInFlight.active = true;
    mInFlight.kind = kind;
    mInFlight.deliveryId = mNextDeliveryId;
    mInFlight.requestedUnits = requestedUnits;
    mInFlight.reportedDeliveredUnits = 0.0f;
    mInFlight.startReservoirUnits = startReservoirUnits;
    mInFlight.timestamp = static_cast<int64_t>(timestamp);

    const int rc = persistInFlight();
    if (rc != 0)
    {
        mInFlight.active = false;
        return rc;
    }
    ++mNextDeliveryId;
    return 0;
}

int DeliveryLedger::updateInFlightDelivery(float deliveredUnits, time_t timestamp)
{
    if (!mInFlight.active)
    {
        return -EINVAL;
    }
    if (!std::isfinite(deliveredUnits) || deliveredUnits < 0.0f || timestamp <= 0)
    {
        LOG_ERR("Invalid in-flight update");
        return -EINVAL;
    }

    if (deliveredUnits > mInFlight.reportedDeliveredUnits)
    {
        mInFlight.reportedDeliveredUnits = deliveredUnits;
        mInFlight.timestamp = static_cast<int64_t>(timestamp);
        return persistInFlight();
    }
    return 0;
}

int DeliveryLedger::commitDelivery(float finalDeliveredUnits, float finalReservoirUnits, bool aborted, time_t timestamp)
{
    if (!mInFlight.active)
    {
        return -EINVAL;
    }
    if (!std::isfinite(finalDeliveredUnits) || finalDeliveredUnits < 0.0f || !std::isfinite(finalReservoirUnits) ||
        finalReservoirUnits < 0.0f || timestamp <= 0)
    {
        LOG_ERR("Invalid commitDelivery parameters");
        return -EINVAL;
    }

    const DeliveryKind kind = mInFlight.kind;
    const float confirmedUnits = std::max(finalDeliveredUnits, mInFlight.reportedDeliveredUnits);

    // 1. Persist history FIRST so power loss cannot erase a completed bolus
    if (mInFlight.deliveryId != mLastCommittedDeliveryId)
    {
        if (confirmedUnits > 0.0f)
        {
            recordConfirmedDelivery(kind, confirmedUnits, timestamp);
        }
        mLastCommittedDeliveryId = mInFlight.deliveryId;
    }

    const int histRc = persistHistory();
    if (histRc != 0)
    {
        // Keep in-flight active so reboot reconciliation still catches this delivery
        LOG_ERR("Failed persisting history during commit (%d); keeping in-flight active", histRc);
        return histRc;
    }
    mPersistedCommittedDeliveryId = mLastCommittedDeliveryId;

    // 2. Clear in-flight marker ONLY after history is durably written
    mInFlight.active = false;
    mInFlight.reportedDeliveredUnits = confirmedUnits;
    const int inflightRc = persistInFlight();

    mPlungerState.reservoirUnits = finalReservoirUnits;
    mPlungerState.reservoirKnown = true;
    const int plungerRc = savePlungerState(mPlungerState);

    const LedgerEventType logType =
        aborted ? LedgerEventType::BOLUS_ABORTED
                : ((kind == DeliveryKind::BOLUS) ? LedgerEventType::BOLUS_DELIVERED : LedgerEventType::BASAL_DELIVERED);
    const int logRc = appendLog(logType, confirmedUnits, 0U, timestamp);

    if (inflightRc != 0)
    {
        return inflightRc;
    }
    if (plungerRc != 0)
    {
        return plungerRc;
    }
    return logRc;
}

ReconciliationResult DeliveryLedger::reconcileAfterReboot(float measuredReservoirUnits, time_t now)
{
    ReconciliationResult result{};
    if (!mInFlight.active)
    {
        return result;
    }

    result.hadInFlight = true;
    result.requestedUnits = mInFlight.requestedUnits;

    // Already recorded in RAM (or loaded from flash after power drop before inflt clear): avoid double-counting
    if (mInFlight.deliveryId != 0U && mInFlight.deliveryId == mLastCommittedDeliveryId)
    {
        if (mPersistedCommittedDeliveryId != mLastCommittedDeliveryId)
        {
            if (persistHistory() != 0)
            {
                LOG_ERR("Failed persisting previously recorded history during reconciliation; keeping in-flight");
                return result;
            }
            mPersistedCommittedDeliveryId = mLastCommittedDeliveryId;
        }
        result.alreadyCommitted = true;
        result.reconciledUnits = 0.0f;
        mInFlight.active = false;
        (void)persistInFlight();
        if (std::isfinite(measuredReservoirUnits) && measuredReservoirUnits >= 0.0f)
        {
            mPlungerState.reservoirUnits = measuredReservoirUnits;
            mPlungerState.reservoirKnown = true;
            (void)savePlungerState(mPlungerState);
        }
        return result;
    }

    float hallDelta = 0.0f;
    if (std::isfinite(measuredReservoirUnits) && measuredReservoirUnits >= 0.0f &&
        measuredReservoirUnits <= mInFlight.startReservoirUnits)
    {
        hallDelta = mInFlight.startReservoirUnits - measuredReservoirUnits;
    }
    else
    {
        LOG_WRN("Invalid or increased Hall reservoir reading during reconciliation; falling back to reported units");
        result.discrepancyDetected = true;
    }

    const float reconciledUnits = std::max(mInFlight.reportedDeliveredUnits, hallDelta);
    if (std::fabs(hallDelta - mInFlight.reportedDeliveredUnits) > HALL_DISCREPANCY_TOLERANCE_U)
    {
        result.discrepancyDetected = true;
    }

    result.reconciledUnits = reconciledUnits;
    const DeliveryKind kind = mInFlight.kind;
    const time_t effectiveTs =
        (now >= static_cast<time_t>(mInFlight.timestamp)) ? now : static_cast<time_t>(mInFlight.timestamp);

    // Persist history FIRST, then clear in-flight
    if (reconciledUnits > 0.0f)
    {
        recordConfirmedDelivery(kind, reconciledUnits, effectiveTs);
    }
    mLastCommittedDeliveryId = mInFlight.deliveryId;
    if (persistHistory() == 0)
    {
        mPersistedCommittedDeliveryId = mLastCommittedDeliveryId;
        mInFlight.active = false;
        (void)persistInFlight();
    }

    if (std::isfinite(measuredReservoirUnits) && measuredReservoirUnits >= 0.0f)
    {
        mPlungerState.reservoirUnits = measuredReservoirUnits;
        mPlungerState.reservoirKnown = true;
        (void)savePlungerState(mPlungerState);
    }

    (void)appendLog(LedgerEventType::BROWNOUT_RECONCILED, reconciledUnits, result.discrepancyDetected ? 1U : 0U,
                    effectiveTs);
    return result;
}

float DeliveryLedger::getDeliveredWithinWindow(time_t now, int64_t windowSeconds) const
{
    if (now <= 0 || windowSeconds <= 0)
    {
        return 0.0f;
    }

    const int64_t nowSec = static_cast<int64_t>(now);
    const int64_t cutoff = nowSec - windowSeconds;
    float total = 0.0f;

    for (size_t i = 0U; i < mBolusCount; ++i)
    {
        const DeliveryRecord &rec = mRecentBoluses[i];
        // Conservatively include future-dated records (e.g., after backward clock correction)
        if (rec.timestamp >= cutoff && std::isfinite(rec.units) && rec.units > 0.0f)
        {
            total += rec.units;
        }
    }

    for (size_t i = 0U; i < mBasalBucketCount; ++i)
    {
        const BasalBucket &bucket = mBasalBuckets[i];
        const int64_t bucketEnd = bucket.bucketStart + BASAL_BUCKET_SECONDS;
        if (bucketEnd >= cutoff && std::isfinite(bucket.units) && bucket.units > 0.0f)
        {
            total += bucket.units;
        }
    }

    if (mInFlight.active && mInFlight.timestamp >= cutoff)
    {
        total += std::max(mInFlight.requestedUnits, mInFlight.reportedDeliveredUnits);
    }

    return total;
}

time_t DeliveryLedger::getNewestDeliveryTimestamp() const
{
    int64_t newest = 0;

    for (size_t i = 0U; i < mBolusCount; ++i)
    {
        newest = std::max(newest, mRecentBoluses[i].timestamp);
    }
    for (size_t i = 0U; i < mBasalBucketCount; ++i)
    {
        newest = std::max(newest, mBasalBuckets[i].bucketStart);
    }
    if (mInFlight.active)
    {
        newest = std::max(newest, mInFlight.timestamp);
    }
    for (size_t i = 0U; i < mLogCount; ++i)
    {
        newest = std::max(newest, mLogRing[i].timestamp);
    }

    return static_cast<time_t>(newest);
}

int DeliveryLedger::saveSafetyLimits(const SafetyLimits &limits)
{
    if (!limits.isValid())
    {
        LOG_ERR("Rejecting invalid SafetyLimits");
        return -EINVAL;
    }

    const int rc = writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), KEY_LIMITS, limits);
    if (rc != 0)
    {
        return rc;
    }
    mLimits = limits;
    return 0;
}

int DeliveryLedger::saveBasalProfile(const BasalProfile &profile)
{
    if (!profile.isValid(mLimits.maxBasalRateUph))
    {
        LOG_ERR("Rejecting invalid BasalProfile");
        return -EINVAL;
    }

    const int rc = writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), KEY_BASAL, profile);
    if (rc != 0)
    {
        return rc;
    }
    mBasalProfile = profile;
    return 0;
}

int DeliveryLedger::savePlungerState(const PlungerState &state)
{
    if (!std::isfinite(state.reservoirUnits) || state.reservoirUnits < 0.0f || state.motorPhase > MAX_MOTOR_PHASE)
    {
        LOG_ERR("Rejecting invalid PlungerState");
        return -EINVAL;
    }

    const int rc = writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), KEY_PLUNGER, state);
    if (rc != 0)
    {
        return rc;
    }
    mPlungerState = state;
    return 0;
}

int DeliveryLedger::saveCalibrationLut(const void *data, size_t len)
{
    if (data == nullptr || len == 0U || len > IStorage::MAX_BLOB_BYTES)
    {
        LOG_ERR("Invalid calibration LUT write (len=%zu)", len);
        return -EINVAL;
    }
    return mStorage.write(KEY_CAL_LUT, data, len);
}

int DeliveryLedger::loadCalibrationLut(void *data, size_t maxLen, size_t &actualLen)
{
    if (data == nullptr || maxLen == 0U)
    {
        actualLen = 0U;
        return -EINVAL;
    }
    return mStorage.read(KEY_CAL_LUT, data, maxLen, actualLen);
}

int DeliveryLedger::appendLog(LedgerEventType type, float units, uint16_t code, time_t timestamp)
{
    if (!std::isfinite(units) || units < 0.0f)
    {
        LOG_ERR("Invalid log entry units");
        return -EINVAL;
    }
    if (timestamp < 0)
    {
        LOG_ERR("Invalid log entry timestamp");
        return -EINVAL;
    }

    LedgerLogEntry entry{};
    entry.sequence = mNextSequence;
    entry.timestamp = static_cast<int64_t>(timestamp);
    entry.units = units;
    entry.code = code;
    entry.type = type;

    mLogRing[mLogHead] = entry;
    mLogHead = (mLogHead + 1U) % MAX_LOG_ENTRIES;
    if (mLogCount < MAX_LOG_ENTRIES)
    {
        ++mLogCount;
    }
    ++mNextSequence;

    return persistLog();
}

bool DeliveryLedger::getLogEntry(size_t indexFromOldest, LedgerLogEntry &outEntry) const
{
    if (indexFromOldest >= mLogCount || mLogCount > MAX_LOG_ENTRIES)
    {
        return false;
    }

    const size_t oldestIndex = (mLogCount < MAX_LOG_ENTRIES) ? 0U : mLogHead;
    const size_t idx = (oldestIndex + indexFromOldest) % MAX_LOG_ENTRIES;
    outEntry = mLogRing[idx];
    return true;
}

void DeliveryLedger::recordBasalBucket(float units, int64_t timestampSec)
{
    const int64_t bucketStart = timestampSec - (timestampSec % BASAL_BUCKET_SECONDS);
    for (size_t i = 0U; i < mBasalBucketCount; ++i)
    {
        if (mBasalBuckets[i].bucketStart == bucketStart)
        {
            mBasalBuckets[i].units += units;
            return;
        }
    }

    mBasalBuckets[mBasalBucketHead] = BasalBucket{bucketStart, units};
    mBasalBucketHead = (mBasalBucketHead + 1U) % MAX_BASAL_BUCKETS;
    if (mBasalBucketCount < MAX_BASAL_BUCKETS)
    {
        ++mBasalBucketCount;
    }
}

void DeliveryLedger::recordConfirmedDelivery(DeliveryKind kind, float units, time_t timestamp)
{
    if (!std::isfinite(units) || units <= 0.0f || timestamp <= 0)
    {
        return;
    }

    if (kind == DeliveryKind::BASAL)
    {
        recordBasalBucket(units, static_cast<int64_t>(timestamp));
    }
    else
    {
        if (mBolusCount == MAX_RECENT_BOLUSES)
        {
            // Fold evicted bolus into 15-min bucket so >32 boluses/hour cannot bypass hourly cap
            const DeliveryRecord &evicted = mRecentBoluses[mBolusHead];
            if (std::isfinite(evicted.units) && evicted.units > 0.0f && evicted.timestamp > 0)
            {
                recordBasalBucket(evicted.units, evicted.timestamp);
            }
        }

        DeliveryRecord rec{};
        rec.timestamp = static_cast<int64_t>(timestamp);
        rec.units = units;
        rec.kind = kind;

        mRecentBoluses[mBolusHead] = rec;
        mBolusHead = (mBolusHead + 1U) % MAX_RECENT_BOLUSES;
        if (mBolusCount < MAX_RECENT_BOLUSES)
        {
            ++mBolusCount;
        }
    }

    mTotalConfirmedUnits += units;
}

int DeliveryLedger::persistHistory()
{
    auto *blob = reinterpret_cast<VersionedBlob<HistoryBlob> *>(mScratch);
    blob->magic = LEDGER_MAGIC;
    blob->version = LEDGER_VERSION;
    blob->reserved = 0U;
    blob->payload.totalConfirmedUnits = mTotalConfirmedUnits;
    blob->payload.nextDeliveryId = mNextDeliveryId;
    blob->payload.lastCommittedDeliveryId = mLastCommittedDeliveryId;
    blob->payload.bolusHead = static_cast<uint16_t>(mBolusHead);
    blob->payload.bolusCount = static_cast<uint16_t>(mBolusCount);
    blob->payload.basalHead = static_cast<uint16_t>(mBasalBucketHead);
    blob->payload.basalCount = static_cast<uint16_t>(mBasalBucketCount);
    blob->payload.boluses = mRecentBoluses;
    blob->payload.basalBuckets = mBasalBuckets;
    return mStorage.write(KEY_HISTORY, blob, sizeof(VersionedBlob<HistoryBlob>));
}

int DeliveryLedger::persistLog()
{
    auto *blob = reinterpret_cast<VersionedBlob<LogBlob> *>(mScratch);
    blob->magic = LEDGER_MAGIC;
    blob->version = LEDGER_VERSION;
    blob->reserved = 0U;
    blob->payload.nextSequence = mNextSequence;
    blob->payload.head = static_cast<uint16_t>(mLogHead);
    blob->payload.count = static_cast<uint16_t>(mLogCount);
    blob->payload.entries = mLogRing;
    return mStorage.write(KEY_LOG, blob, sizeof(VersionedBlob<LogBlob>));
}

int DeliveryLedger::persistInFlight()
{
    return writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), KEY_INFLIGHT, mInFlight);
}
