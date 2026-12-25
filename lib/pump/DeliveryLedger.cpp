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
    constexpr uint32_t LEDGER_MAGIC = 0x49424C31U; // "IBL1"
    constexpr uint16_t LEDGER_VERSION = 1U;
    constexpr float HALL_DISCREPANCY_TOLERANCE_U = 0.05f;

    constexpr char KEY_LIMITS[] = "limits";
    constexpr char KEY_BASAL[] = "basal";
    constexpr char KEY_PLUNGER[] = "plunger";
    constexpr char KEY_INFLIGHT[] = "inflt";
    constexpr char KEY_HISTORY[] = "hist";
    constexpr char KEY_LOG[] = "log";
    constexpr char KEY_CAL_LUT[] = "calLut";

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
        uint16_t head;
        uint16_t count;
        std::array<DeliveryRecord, DeliveryLedger::MAX_RECENT_DELIVERIES> records;
    };

    struct LogBlob
    {
        uint32_t nextSequence;
        uint16_t head;
        uint16_t count;
        std::array<LedgerLogEntry, DeliveryLedger::MAX_LOG_ENTRIES> entries;
    };

    static_assert(sizeof(VersionedBlob<SafetyLimits>) <= IStorage::MAX_BLOB_BYTES, "SafetyLimits exceeds NVS sector");
    static_assert(sizeof(VersionedBlob<BasalProfile>) <= IStorage::MAX_BLOB_BYTES, "BasalProfile exceeds NVS sector");
    static_assert(sizeof(VersionedBlob<PlungerState>) <= IStorage::MAX_BLOB_BYTES, "PlungerState exceeds NVS sector");
    static_assert(sizeof(VersionedBlob<InFlightDelivery>) <= IStorage::MAX_BLOB_BYTES, "InFlight exceeds NVS sector");
    static_assert(sizeof(VersionedBlob<HistoryBlob>) <= IStorage::MAX_BLOB_BYTES, "HistoryBlob exceeds NVS sector");
    static_assert(sizeof(VersionedBlob<LogBlob>) <= IStorage::MAX_BLOB_BYTES, "LogBlob exceeds NVS sector");

    template <typename T> int writeVersioned(IStorage &storage, const char *key, const T &payload)
    {
        if (key == nullptr || key[0] == '\0')
        {
            return -EINVAL;
        }
        VersionedBlob<T> blob{};
        blob.magic = LEDGER_MAGIC;
        blob.version = LEDGER_VERSION;
        blob.reserved = 0U;
        blob.payload = payload;
        return storage.write(key, &blob, sizeof(blob));
    }

    template <typename T> bool readVersioned(IStorage &storage, const char *key, T &outPayload)
    {
        if (key == nullptr || key[0] == '\0')
        {
            return false;
        }
        VersionedBlob<T> blob{};
        size_t actualLen = 0U;
        const int rc = storage.read(key, &blob, sizeof(blob), actualLen);
        if (rc != 0 || actualLen != sizeof(blob))
        {
            return false;
        }
        if (blob.magic != LEDGER_MAGIC || blob.version != LEDGER_VERSION)
        {
            LOG_WRN("Corrupted or incompatible blob for key %s", key);
            return false;
        }
        outPayload = blob.payload;
        return true;
    }
} // namespace

DeliveryLedger::DeliveryLedger(IStorage &storage) : mStorage(storage)
{
    // Safe default 24h basal profile: 0.0 U/h until configured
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

    loadAllState();
    return 0;
}

void DeliveryLedger::loadAllState()
{
    SafetyLimits loadedLimits{};
    if (readVersioned(mStorage, KEY_LIMITS, loadedLimits) && loadedLimits.isValid())
    {
        mLimits = loadedLimits;
    }

    BasalProfile loadedBasal{};
    if (readVersioned(mStorage, KEY_BASAL, loadedBasal) && loadedBasal.isValid(mLimits.maxBasalRateUph))
    {
        mBasalProfile = loadedBasal;
    }

    PlungerState loadedPlunger{};
    if (readVersioned(mStorage, KEY_PLUNGER, loadedPlunger) && std::isfinite(loadedPlunger.reservoirUnits) &&
        loadedPlunger.reservoirUnits >= 0.0f && loadedPlunger.motorPhase <= MAX_MOTOR_PHASE)
    {
        mPlungerState = loadedPlunger;
    }

    InFlightDelivery loadedInFlight{};
    if (readVersioned(mStorage, KEY_INFLIGHT, loadedInFlight) && std::isfinite(loadedInFlight.requestedUnits) &&
        std::isfinite(loadedInFlight.reportedDeliveredUnits) && std::isfinite(loadedInFlight.startReservoirUnits))
    {
        mInFlight = loadedInFlight;
    }

    HistoryBlob hist{};
    if (readVersioned(mStorage, KEY_HISTORY, hist) && hist.count <= MAX_RECENT_DELIVERIES &&
        hist.head < MAX_RECENT_DELIVERIES && std::isfinite(hist.totalConfirmedUnits) &&
        hist.totalConfirmedUnits >= 0.0f)
    {
        mTotalConfirmedUnits = hist.totalConfirmedUnits;
        mRecentHead = hist.head;
        mRecentCount = hist.count;
        mRecentDeliveries = hist.records;
    }

    LogBlob logBlob{};
    if (readVersioned(mStorage, KEY_LOG, logBlob) && logBlob.count <= MAX_LOG_ENTRIES &&
        logBlob.head < MAX_LOG_ENTRIES && logBlob.nextSequence >= 1U)
    {
        mNextSequence = logBlob.nextSequence;
        mLogHead = logBlob.head;
        mLogCount = logBlob.count;
        mLogRing = logBlob.entries;
    }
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

    mInFlight.active = false;
    mInFlight.reportedDeliveredUnits = confirmedUnits;
    const int inflightRc = persistInFlight();

    if (confirmedUnits > 0.0f)
    {
        recordConfirmedDelivery(kind, confirmedUnits, timestamp);
    }

    mPlungerState.reservoirUnits = finalReservoirUnits;
    mPlungerState.reservoirKnown = true;
    const int plungerRc = savePlungerState(mPlungerState);
    const int histRc = persistHistory();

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
    if (histRc != 0)
    {
        return histRc;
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

    // Conservative reconciliation: never underestimate delivered insulin
    const float reconciledUnits = std::max(mInFlight.reportedDeliveredUnits, hallDelta);
    if (std::fabs(hallDelta - mInFlight.reportedDeliveredUnits) > HALL_DISCREPANCY_TOLERANCE_U)
    {
        result.discrepancyDetected = true;
    }

    result.reconciledUnits = reconciledUnits;
    const DeliveryKind kind = mInFlight.kind;
    const time_t effectiveTs = (now > 0) ? now : static_cast<time_t>(mInFlight.timestamp);

    mInFlight.active = false;
    (void)persistInFlight();

    if (reconciledUnits > 0.0f)
    {
        recordConfirmedDelivery(kind, reconciledUnits, effectiveTs);
        (void)persistHistory();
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

    for (size_t i = 0U; i < mRecentCount; ++i)
    {
        const DeliveryRecord &rec = mRecentDeliveries[i];
        if (rec.timestamp >= cutoff && rec.timestamp <= nowSec && std::isfinite(rec.units) && rec.units > 0.0f)
        {
            total += rec.units;
        }
    }

    if (mInFlight.active && mInFlight.timestamp >= cutoff && mInFlight.timestamp <= nowSec)
    {
        total += std::max(mInFlight.requestedUnits, mInFlight.reportedDeliveredUnits);
    }

    return total;
}

float DeliveryLedger::getLinearIob(time_t now, uint16_t insulinActionMinutes) const
{
    if (now <= 0 || insulinActionMinutes == 0U)
    {
        return 0.0f;
    }

    const int64_t nowSec = static_cast<int64_t>(now);
    const int64_t diaSec = static_cast<int64_t>(insulinActionMinutes) * 60;
    float iob = 0.0f;

    for (size_t i = 0U; i < mRecentCount; ++i)
    {
        const DeliveryRecord &rec = mRecentDeliveries[i];
        if (!std::isfinite(rec.units) || rec.units <= 0.0f)
        {
            continue;
        }
        const int64_t elapsed = nowSec - rec.timestamp;
        if (elapsed >= 0 && elapsed < diaSec)
        {
            const float remainingFraction = static_cast<float>(diaSec - elapsed) / static_cast<float>(diaSec);
            iob += rec.units * remainingFraction;
        }
    }

    if (mInFlight.active)
    {
        iob += std::max(mInFlight.requestedUnits, mInFlight.reportedDeliveredUnits);
    }

    return iob;
}

int DeliveryLedger::saveSafetyLimits(const SafetyLimits &limits)
{
    if (!limits.isValid())
    {
        LOG_ERR("Rejecting invalid SafetyLimits");
        return -EINVAL;
    }

    const int rc = writeVersioned(mStorage, KEY_LIMITS, limits);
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

    const int rc = writeVersioned(mStorage, KEY_BASAL, profile);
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

    const int rc = writeVersioned(mStorage, KEY_PLUNGER, state);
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

void DeliveryLedger::recordConfirmedDelivery(DeliveryKind kind, float units, time_t timestamp)
{
    if (!std::isfinite(units) || units <= 0.0f || timestamp <= 0)
    {
        return;
    }

    DeliveryRecord rec{};
    rec.timestamp = static_cast<int64_t>(timestamp);
    rec.units = units;
    rec.kind = kind;

    mRecentDeliveries[mRecentHead] = rec;
    mRecentHead = (mRecentHead + 1U) % MAX_RECENT_DELIVERIES;
    if (mRecentCount < MAX_RECENT_DELIVERIES)
    {
        ++mRecentCount;
    }
    mTotalConfirmedUnits += units;
}

int DeliveryLedger::persistHistory()
{
    HistoryBlob hist{};
    hist.totalConfirmedUnits = mTotalConfirmedUnits;
    hist.head = static_cast<uint16_t>(mRecentHead);
    hist.count = static_cast<uint16_t>(mRecentCount);
    hist.records = mRecentDeliveries;
    return writeVersioned(mStorage, KEY_HISTORY, hist);
}

int DeliveryLedger::persistLog()
{
    LogBlob logBlob{};
    logBlob.nextSequence = mNextSequence;
    logBlob.head = static_cast<uint16_t>(mLogHead);
    logBlob.count = static_cast<uint16_t>(mLogCount);
    logBlob.entries = mLogRing;
    return writeVersioned(mStorage, KEY_LOG, logBlob);
}

int DeliveryLedger::persistInFlight()
{
    return writeVersioned(mStorage, KEY_INFLIGHT, mInFlight);
}
