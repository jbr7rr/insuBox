#include <pump/DeliveryLedger.h>
#include <utils/TimeZonePlaces.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

#define LOG_LEVEL LOG_LEVEL_WRN
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_delivery_ledger);

namespace
{
    constexpr uint32_t LEDGER_MAGIC = 0x49424C32U; // "IBL2"
    constexpr uint16_t LEDGER_VERSION = 2U;        // Bump whenever any persisted struct layout changes
    constexpr float HALL_DISCREPANCY_TOLERANCE_U = 0.05f;

    constexpr char KEY_LIMITS[] = "limits";
    constexpr char KEY_BASAL[] = "basal";
    constexpr char KEY_PLUNGER[] = "plunger";
    constexpr char KEY_INFLIGHT[] = "inflt";
    constexpr char KEY_HISTORY[] = "hist";
    constexpr char KEY_HISTORY_SHIFT[] = "shift";
    constexpr char KEY_CAL_LUT[] = "calLut";
    constexpr char KEY_FAULTS[] = "faults";
    constexpr char KEY_TIME_ZONE[] = "zone";
    constexpr char KEY_THERAPY_STOPPED[] = "stopped";
    constexpr int64_t SECONDS_PER_DAY = 86400;

    void formatLogPageKey(uint8_t pageIdx, char *outKey, size_t outSize)
    {
        (void)std::snprintf(outKey, outSize, "lg%02u", static_cast<unsigned>(pageIdx));
    }

    constexpr uint8_t CORRUPT_LIMITS = 1U << 0;
    constexpr uint8_t CORRUPT_BASAL = 1U << 1;
    constexpr uint8_t CORRUPT_PLUNGER = 1U << 2;
    constexpr uint8_t CORRUPT_INFLIGHT = 1U << 3;
    constexpr uint8_t CORRUPT_HISTORY = 1U << 4;
    constexpr uint16_t HISTORY_DAY_INCOMPLETE = 1U; ///< In the reserved field of the history blob.
    constexpr uint8_t CORRUPT_FAULTS = 1U << 5;
    constexpr int64_t ONE_HOUR_SECONDS = 3600;

    struct FaultLockoutBlob
    {
        uint8_t latchedFaultMask{FaultLockoutFlags::NONE};
    };

    enum class BlobStatus : uint8_t
    {
        OK = 0U,
        NOT_FOUND = 1U,
        ERROR = 2U,
        READ_FAILED = 3U ///< Can be temporary: the data may still be good
    };

    template <typename T> struct VersionedBlob
    {
        uint32_t magic;
        uint16_t version;
        uint16_t reserved;
        T payload;
    };

    /// History as written by firmware without separate bolus and basal totals.
    struct HistoryBlobV1
    {
        float totalConfirmedUnits;
        uint32_t nextDeliveryId;
        uint32_t lastCommittedDeliveryId;
        int32_t currentLocalDay;
        float dailyBolusUnits;
        float dailyBasalUnits;
        uint16_t bolusHead;
        uint16_t bolusCount;
        uint16_t basalHead;
        uint16_t basalCount;
        std::array<DeliveryRecord, DeliveryLedger::MAX_RECENT_BOLUSES> boluses;
        std::array<BasalBucket, DeliveryLedger::MAX_BASAL_BUCKETS> basalBuckets;
    };

    /// New fields go at the end, so history from before an update still loads.
    struct HistoryBlob : HistoryBlobV1
    {
        double deliveredBolusUnits;
        double deliveredBasalUnits;
        int64_t appliedShiftSec;   // Part of MissedShiftBlob::totalSec that these timestamps already contain
        int64_t appliedShiftCheck; // ~appliedShiftSec
    };

    /// Total of all clock corrections made while the history could not be read.
    struct MissedShiftBlob
    {
        int64_t totalSec;
        int64_t check; // ~totalSec: a damaged value would move every delivery timestamp
    };

    struct TherapyStateBlob
    {
        uint32_t code;
    };

    // All bits differ, so damaged data cannot turn a stop into a resume
    constexpr uint32_t THERAPY_RUNNING_CODE = 0xA5C33C5AU;
    constexpr uint32_t THERAPY_STOPPED_CODE = ~THERAPY_RUNNING_CODE;

    struct TimeZoneBlob
    {
        static constexpr size_t NAME_SIZE = 32U;

        std::array<char, NAME_SIZE> placeName; // IANA name: the index changes when the list is updated
        int16_t standardOffsetMinutes;
        int16_t dstOffsetMinutes;
        TimeZoneSource source;
        uint8_t confirmPhoneZone;
    };

    struct LogPageBlob
    {
        uint32_t firstSequence;
        uint16_t count;
        uint16_t pageIndex;
        std::array<LedgerLogEntry, DeliveryLedger::LOG_PAGE_ENTRIES> entries;
    };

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
        if (rc != 0 && rc != -ENOSPC)
        {
            LOG_ERR("Storage read failed for key %s (rc=%d)", key, rc);
            return BlobStatus::READ_FAILED;
        }
        if (rc != 0 || actualLen != sizeof(VersionedBlob<T>))
        {
            LOG_ERR("Storage read failed for key %s (rc=%d len=%zu)", key, rc, actualLen);
            return BlobStatus::ERROR;
        }
        if (blob->magic != LEDGER_MAGIC || blob->version != LEDGER_VERSION)
        {
            LOG_ERR("Corrupted or incompatible blob for key %s (version=%u)", key,
                    static_cast<unsigned>(blob->version));
            return BlobStatus::ERROR;
        }
        outPayload = blob->payload;
        return BlobStatus::OK;
    }
} // namespace

DeliveryLedger::DeliveryLedger(IStorage &storage) : mStorage(storage)
{
    static_assert(sizeof(VersionedBlob<SafetyLimits>) <= SCRATCH_BUFFER_BYTES, "SafetyLimits exceeds scratch");
    static_assert(sizeof(VersionedBlob<BasalProfile>) <= SCRATCH_BUFFER_BYTES, "BasalProfile exceeds scratch");
    static_assert(sizeof(VersionedBlob<PlungerState>) <= SCRATCH_BUFFER_BYTES, "PlungerState exceeds scratch");
    static_assert(sizeof(VersionedBlob<InFlightDelivery>) <= SCRATCH_BUFFER_BYTES, "InFlight exceeds scratch");
    static_assert(sizeof(VersionedBlob<TimeZoneBlob>) <= SCRATCH_BUFFER_BYTES, "TimeZoneBlob exceeds scratch");
    static_assert(alignof(HistoryBlob) == alignof(HistoryBlobV1) &&
                      sizeof(HistoryBlob) == sizeof(HistoryBlobV1) + 2U * sizeof(double) + 2U * sizeof(int64_t),
                  "Old history must keep its place");
    static_assert(sizeof(VersionedBlob<HistoryBlob>) <= SCRATCH_BUFFER_BYTES, "HistoryBlob exceeds scratch");
    static_assert(sizeof(VersionedBlob<LogPageBlob>) <= SCRATCH_BUFFER_BYTES, "LogPageBlob exceeds scratch");
    static_assert(sizeof(VersionedBlob<FaultLockoutBlob>) <= SCRATCH_BUFFER_BYTES, "FaultLockoutBlob exceeds scratch");
    static_assert(SCRATCH_BUFFER_BYTES <= IStorage::MAX_BLOB_BYTES, "Scratch exceeds NVS sector limit");

    mBasalProfile.segmentCount = 1U;
    mBasalProfile.segments[0] = BasalSegment{0U, 0.0f};
}

int DeliveryLedger::init()
{
    const int rc = mStorage.init();
    if (rc != 0)
    {
        mStorageInitFailed = true;
        LOG_ERR("DeliveryLedger storage init failed: %d", rc);
        return rc;
    }

    mStorageInitFailed = false;
    return loadAllState();
}

int DeliveryLedger::loadAllState()
{
    mCorruptKeysMask = 0U;
    mBasalProfileClampedOnInit = false;

    SafetyLimits loadedLimits{};
    const BlobStatus limStatus =
        readVersionedFromScratch(mStorage, mScratch, sizeof(mScratch), KEY_LIMITS, loadedLimits);
    if (limStatus == BlobStatus::OK && loadedLimits.isValid())
    {
        mLimits = loadedLimits;
    }
    else if (limStatus != BlobStatus::NOT_FOUND)
    {
        mCorruptKeysMask |= CORRUPT_LIMITS;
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
        mCorruptKeysMask |= CORRUPT_BASAL;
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
        mCorruptKeysMask |= CORRUPT_PLUNGER;
    }

    const int inFlightRc = loadInFlight();
    if (inFlightRc != 0 && inFlightRc != -ENOENT)
    {
        mCorruptKeysMask |= CORRUPT_INFLIGHT;
    }

    loadTimeZone();
    loadTherapyStopped();

    const int historyRc = loadHistory();
    loadLogPages();
    if (historyRc != 0 && historyRc != -ENOENT)
    {
        mCorruptKeysMask |= CORRUPT_HISTORY;
    }

    FaultLockoutBlob loadedFaults{};
    const BlobStatus faultsStatus =
        readVersionedFromScratch(mStorage, mScratch, sizeof(mScratch), KEY_FAULTS, loadedFaults);
    if (faultsStatus == BlobStatus::OK && (loadedFaults.latchedFaultMask & ~FaultLockoutFlags::PERSISTED_MASK) == 0U)
    {
        mLatchedFaultMask = loadedFaults.latchedFaultMask;
    }
    else if (faultsStatus != BlobStatus::NOT_FOUND)
    {
        mCorruptKeysMask |= CORRUPT_FAULTS;
    }

    keepNextDeliveryIdAfterInFlight();

    return (mCorruptKeysMask != 0U) ? -EIO : 0;
}

int DeliveryLedger::loadInFlight()
{
    InFlightDelivery loaded{};
    const BlobStatus status = readVersionedFromScratch(mStorage, mScratch, sizeof(mScratch), KEY_INFLIGHT, loaded);
    if (status == BlobStatus::NOT_FOUND)
    {
        return -ENOENT;
    }
    if (status == BlobStatus::READ_FAILED)
    {
        return -EIO;
    }
    if (status != BlobStatus::OK || !std::isfinite(loaded.requestedUnits) ||
        !std::isfinite(loaded.reportedDeliveredUnits) || !std::isfinite(loaded.startReservoirUnits))
    {
        return -EILSEQ;
    }
    mInFlight = loaded;
    return 0;
}

int DeliveryLedger::recoverInFlight()
{
    const int loadRc = loadInFlight();
    if (loadRc == 0)
    {
        keepNextDeliveryIdAfterInFlight();
        return 0;
    }
    if (loadRc == -EIO)
    {
        LOG_ERR("Interrupted delivery still not readable; delivery stays blocked");
        return loadRc;
    }
    mInFlight = InFlightDelivery{};
    return persistInFlight();
}

int DeliveryLedger::loadHistory()
{
    const int shiftRc = loadMissedShift();
    const int historyRc = readHistory();
    if (historyRc != 0 && historyRc != -ENOENT)
    {
        return historyRc;
    }
    if (shiftRc != 0)
    {
        return shiftRc; // The age of the insulin is not known
    }
    if (historyRc == -ENOENT)
    {
        mAppliedShiftSec = mMissedShiftSec; // Nothing to move: never apply it to later insulin
        mUnsavedShiftSec = 0;
        return historyRc;
    }
    if (mMissedShiftStored && mAppliedShiftDamaged)
    {
        LOG_ERR("Damaged applied clock correction: the age of the insulin is not known");
        return -EILSEQ;
    }
    if (!mMissedShiftStored && (mAppliedShiftSec != 0 || mAppliedShiftDamaged))
    {
        // Without a total nothing is missing: the total was lost or this field is damaged. Keep the timestamps.
        LOG_ERR("Ignoring an applied clock correction without a total");
        mAppliedShiftSec = 0;
        const int rc = persistHistory();
        if (rc != 0)
        {
            return rc;
        }
    }
    return applyMissedShift();
}

int DeliveryLedger::loadMissedShift()
{
    mMissedShiftLoaded = false;
    mMissedShiftSec = 0;

    MissedShiftBlob loaded{};
    const BlobStatus status = readVersionedFromScratch(mStorage, mScratch, sizeof(mScratch), KEY_HISTORY_SHIFT, loaded);
    if (status == BlobStatus::READ_FAILED)
    {
        return -EIO;
    }
    if (status == BlobStatus::ERROR || (status == BlobStatus::OK && loaded.check != ~loaded.totalSec))
    {
        LOG_ERR("Damaged clock correction total");
        return -EILSEQ;
    }
    mMissedShiftSec = loaded.totalSec;
    mMissedShiftStored = status == BlobStatus::OK;
    mMissedShiftLoaded = true;
    return 0;
}

int DeliveryLedger::storeMissedShift(int64_t totalSec)
{
    const int rc = writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), KEY_HISTORY_SHIFT,
                                           MissedShiftBlob{totalSec, ~totalSec});
    if (rc == 0)
    {
        mMissedShiftSec = totalSec;
        mMissedShiftStored = true;
        mMissedShiftLoaded = true;
    }
    return rc;
}

int DeliveryLedger::rememberShift(int64_t deltaSec)
{
    mUnsavedShiftSec += deltaSec;
    if (mStorageInitFailed || !mMissedShiftLoaded)
    {
        return -EIO; // Kept in RAM: there may be an older correction that cannot be read
    }
    const int rc = storeMissedShift(mMissedShiftSec + mUnsavedShiftSec);
    if (rc == 0)
    {
        mUnsavedShiftSec = 0;
    }
    return rc;
}

int DeliveryLedger::applyMissedShift()
{
    const int64_t deltaSec = mMissedShiftSec - mAppliedShiftSec + mUnsavedShiftSec;
    if (deltaSec != 0)
    {
        LOG_WRN("Moving the history by %lld s for missed clock corrections", static_cast<long long>(deltaSec));
        (void)moveHistory(deltaSec, std::numeric_limits<int64_t>::max());
    }
    if (deltaSec != 0 || mAppliedShiftSec != mMissedShiftSec)
    {
        mAppliedShiftSec = mMissedShiftSec;
        const int rc = persistHistory(); // Timestamps and applied total in one write
        if (rc != 0)
        {
            return rc;
        }
    }
    mUnsavedShiftSec = 0;
    return 0;
}

bool DeliveryLedger::moveHistory(int64_t deltaSec, int64_t latestSec)
{
    bool modified = false;
    for (size_t i = 0U; i < mBolusCount; ++i)
    {
        if (mRecentBoluses[i].timestamp > 0)
        {
            mRecentBoluses[i].timestamp = std::clamp<int64_t>(mRecentBoluses[i].timestamp + deltaSec, 1, latestSec);
            modified = true;
        }
    }
    for (size_t i = 0U; i < mBasalBucketCount; ++i)
    {
        mBasalBuckets[i].bucketStart = std::clamp<int64_t>(mBasalBuckets[i].bucketStart + deltaSec, 0, latestSec);
        modified = true;
    }
    return modified;
}

int DeliveryLedger::readHistory()
{
    size_t histLen = 0U;
    auto *histBlob = reinterpret_cast<VersionedBlob<HistoryBlob> *>(mScratch);
    const int histRc = mStorage.read(KEY_HISTORY, histBlob, sizeof(VersionedBlob<HistoryBlob>), histLen);
    if (histRc == 0)
    {
        HistoryBlob &history = histBlob->payload;
        const bool isKnownSize =
            histLen >= sizeof(VersionedBlob<HistoryBlobV1>) && histLen <= sizeof(VersionedBlob<HistoryBlob>);
        if (isKnownSize)
        {
            std::memset(mScratch + histLen, 0, sizeof(mScratch) - histLen); // Fields that older firmware did not have
        }
        if (isKnownSize && histBlob->magic == LEDGER_MAGIC && histBlob->version == LEDGER_VERSION &&
            history.bolusCount <= MAX_RECENT_BOLUSES && history.bolusHead < MAX_RECENT_BOLUSES &&
            history.basalCount <= MAX_BASAL_BUCKETS && history.basalHead < MAX_BASAL_BUCKETS &&
            std::isfinite(history.totalConfirmedUnits) && history.totalConfirmedUnits >= 0.0f &&
            std::isfinite(history.dailyBolusUnits) && history.dailyBolusUnits >= 0.0f &&
            std::isfinite(history.dailyBasalUnits) && history.dailyBasalUnits >= 0.0f && history.nextDeliveryId >= 1U &&
            std::isfinite(history.deliveredBolusUnits) && history.deliveredBolusUnits >= 0.0 &&
            std::isfinite(history.deliveredBasalUnits) && history.deliveredBasalUnits >= 0.0)
        {
            mTotalConfirmedUnits = history.totalConfirmedUnits;
            mNextDeliveryId = history.nextDeliveryId;
            mLastCommittedDeliveryId = history.lastCommittedDeliveryId;
            mPersistedCommittedDeliveryId = history.lastCommittedDeliveryId;
            mCurrentLocalDay = history.currentLocalDay;
            mDayIncomplete = (histBlob->reserved & HISTORY_DAY_INCOMPLETE) != 0U;
            const bool hasShift = histLen == sizeof(VersionedBlob<HistoryBlob>);
            mAppliedShiftSec = hasShift ? history.appliedShiftSec : 0;
            mAppliedShiftDamaged = hasShift && history.appliedShiftCheck != ~history.appliedShiftSec;
            mDailyBolusUnits = history.dailyBolusUnits;
            mDailyBasalUnits = history.dailyBasalUnits;
            mDeliveredBolusUnits = history.deliveredBolusUnits;
            mDeliveredBasalUnits = history.deliveredBasalUnits;
            mBolusHead = history.bolusHead;
            mBolusCount = history.bolusCount;
            mRecentBoluses = history.boluses;
            mBasalBucketHead = history.basalHead;
            mBasalBucketCount = history.basalCount;
            mBasalBuckets = history.basalBuckets;
        }
        else
        {
            LOG_ERR("Corrupted history blob in storage");
            return -EILSEQ;
        }
    }
    else if (histRc != -ENOENT)
    {
        LOG_ERR("Failed reading history blob: %d", histRc);
    }
    return (histRc == -ENOSPC) ? -EILSEQ : histRc; // Larger than any history: damaged, not a read error
}

void DeliveryLedger::loadLogPages()
{
    mLogPageMeta = {};
    mActiveLogPage = {};
    mReadCachePage = {};
    mReadCachePageIdx = static_cast<uint8_t>(LOG_PAGE_COUNT);
    mActiveLogPageIdx = 0U;
    mActiveLogPageCount = 0U;
    mPhysicalLogCount = 0U;
    mNextSequence = 1U;
    mLogLoadIncomplete = false;

    uint32_t maxLastSeq = 0U;
    bool foundAny = false;
    char key[8] = {};

    for (size_t p = 0U; p < LOG_PAGE_COUNT; ++p)
    {
        formatLogPageKey(static_cast<uint8_t>(p), key, sizeof(key));
        size_t pageLen = 0U;
        auto *pageBlob = reinterpret_cast<VersionedBlob<LogPageBlob> *>(mScratch);
        const int rc = mStorage.read(key, pageBlob, sizeof(VersionedBlob<LogPageBlob>), pageLen);
        if (rc == -ENOENT)
        {
            continue;
        }
        if (rc != 0)
        {
            // Transient storage read error: preserve intact flash data and defer appends until rescan succeeds
            LOG_WRN("Transient read error on log page %s (rc=%d); preserving page", key, rc);
            mLogLoadIncomplete = true;
            continue;
        }

        const LogPageBlob &page = pageBlob->payload;
        if (pageLen != sizeof(VersionedBlob<LogPageBlob>) || pageBlob->magic != LEDGER_MAGIC ||
            pageBlob->version != LEDGER_VERSION || page.count == 0U || page.count > LOG_PAGE_ENTRIES ||
            page.pageIndex != p || page.firstSequence == 0U)
        {
            LOG_WRN("Corrupted log page %s (len=%zu); removing page", key, pageLen);
            (void)mStorage.remove(key);
            continue;
        }

        mLogPageMeta[p].firstSequence = page.firstSequence;
        mLogPageMeta[p].count = page.count;
        mLogPageMeta[p].valid = true;
        mPhysicalLogCount += page.count;

        const uint32_t lastSeq = page.firstSequence + static_cast<uint32_t>(page.count) - 1U;
        if (!foundAny || lastSeq > maxLastSeq)
        {
            foundAny = true;
            maxLastSeq = lastSeq;
            mActiveLogPageIdx = static_cast<uint8_t>(p);
            mActiveLogPageCount = page.count;
            mActiveLogPage = page.entries;
        }
    }

    if (foundAny)
    {
        mNextSequence = maxLastSeq + 1U;
    }
}

int DeliveryLedger::recoverHistory(time_t now)
{
    mCorruptKeysMask = static_cast<uint8_t>(mCorruptKeysMask & ~CORRUPT_HISTORY);
    // A read error can be temporary: never throw away recent insulin that is still in flash
    const int loadRc = loadHistory();
    if (loadRc == 0)
    {
        keepNextDeliveryIdAfterInFlight();
        if (mClockConfirmationMissed)
        {
            mClockConfirmationMissed = false;
            (void)clampFutureDeliveryTimestamps(now);
            restartDayAfterClockCorrection(now);
        }
        return 0;
    }
    if (loadRc != -ENOENT && loadRc != -EILSEQ)
    {
        LOG_ERR("History still not available (%d); delivery stays blocked", loadRc);
        mCorruptKeysMask |= CORRUPT_HISTORY;
        return loadRc;
    }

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
    mCurrentLocalDay = -1;
    mDayIncomplete = true;
    mDailyBolusUnits = 0.0f;
    mDailyBasalUnits = 0.0f;
    mDeliveredBolusUnits = 0.0;
    mDeliveredBasalUnits = 0.0;
    mUnsavedShiftSec = 0;
    mClockConfirmationMissed = false;
    mAppliedShiftSec = mMissedShiftSec;
    keepNextDeliveryIdAfterInFlight();
    int rc = persistHistory();
    if (rc == 0 && !mMissedShiftLoaded)
    {
        rc = storeMissedShift(0); // Damaged. After the history, so a power loss in between is still noticed
    }
    if (rc != 0)
    {
        mCorruptKeysMask |= CORRUPT_HISTORY;
    }
    return rc;
}

void DeliveryLedger::keepNextDeliveryIdAfterInFlight()
{
    if (mInFlight.active && mInFlight.deliveryId >= mNextDeliveryId)
    {
        mNextDeliveryId = mInFlight.deliveryId + 1U;
    }
}

int DeliveryLedger::resetCorruptedState(time_t now)
{
    if (mStorageInitFailed)
    {
        const int initRc = mStorage.init();
        if (initRc != 0)
        {
            return initRc;
        }
        mStorageInitFailed = false;
        // Reload persisted state first so healthy keys (limits, profile, history) are preserved
        (void)loadAllState();
    }

    int firstErr = 0;
    if ((mCorruptKeysMask & CORRUPT_LIMITS) != 0U)
    {
        mLimits = SafetyLimits{};
        firstErr = writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), KEY_LIMITS, mLimits);
    }

    if ((mCorruptKeysMask & CORRUPT_BASAL) != 0U)
    {
        mBasalProfile = BasalProfile{};
        mBasalProfile.segmentCount = 1U;
        mBasalProfile.segments[0] = BasalSegment{0U, 0.0f};
        const int rc = writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), KEY_BASAL, mBasalProfile);
        if (firstErr == 0)
        {
            firstErr = rc;
        }
    }

    if ((mCorruptKeysMask & CORRUPT_PLUNGER) != 0U)
    {
        mPlungerState = PlungerState{};
    }
    // Always require re-priming after a storage fault reset
    mPlungerState.primed = false;
    {
        const int rc = writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), KEY_PLUNGER, mPlungerState);
        if (firstErr == 0)
        {
            firstErr = rc;
        }
    }

    if ((mCorruptKeysMask & CORRUPT_INFLIGHT) != 0U)
    {
        const int rc = recoverInFlight();
        if (firstErr == 0)
        {
            firstErr = rc;
        }
    }

    if ((mCorruptKeysMask & CORRUPT_HISTORY) != 0U)
    {
        const int rc = recoverHistory(now);
        if (firstErr == 0)
        {
            firstErr = rc;
        }
    }

    if ((mCorruptKeysMask & CORRUPT_FAULTS) != 0U)
    {
        mLatchedFaultMask = FaultLockoutFlags::NONE;
        const FaultLockoutBlob cleared{FaultLockoutFlags::NONE};
        const int rc = writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), KEY_FAULTS, cleared);
        if (firstErr == 0)
        {
            firstErr = rc;
        }
    }

    // Preserve healthy event log; append an audit record for the fault reset
    (void)appendLog(LedgerEventType::FAULT, 0.0f, 1U, (now > 0) ? now : 0);

    if (firstErr == 0)
    {
        mCorruptKeysMask = 0U;
        mBasalProfileClampedOnInit = false;
    }
    return firstErr;
}

int DeliveryLedger::shiftDeliveryTimestamps(int64_t deltaSec, time_t now)
{
    if (now <= 0)
    {
        return -EINVAL;
    }
    if (deltaSec == 0)
    {
        return 0;
    }

    const int64_t nowSec = static_cast<int64_t>(now);
    int rc = 0;
    if (!isDeliveredTotalValid())
    {
        rc = rememberShift(deltaSec);
    }
    else if (moveHistory(deltaSec, nowSec))
    {
        rc = persistHistory();
    }
    if (mInFlight.active)
    {
        const int64_t shifted = mInFlight.timestamp + deltaSec;
        mInFlight.timestamp = std::clamp<int64_t>(shifted, 1, nowSec);
        const int infltRc = persistInFlight();
        if (rc == 0)
        {
            rc = infltRc;
        }
    }
    return rc;
}

int DeliveryLedger::clampFutureDeliveryTimestamps(time_t now)
{
    if (now <= 0)
    {
        return -EINVAL;
    }

    const int64_t nowSec = static_cast<int64_t>(now);
    const int64_t nowBucket = nowSec - (nowSec % BASAL_BUCKET_SECONDS);
    bool modifiedHistory = false;
    for (size_t i = 0U; i < mBolusCount; ++i)
    {
        if (mRecentBoluses[i].timestamp > nowSec)
        {
            mRecentBoluses[i].timestamp = nowSec;
            modifiedHistory = true;
        }
    }
    for (size_t i = 0U; i < mBasalBucketCount; ++i)
    {
        if (mBasalBuckets[i].bucketStart > nowBucket)
        {
            mBasalBuckets[i].bucketStart = nowBucket;
            modifiedHistory = true;
        }
    }

    int rc = 0;
    if (modifiedHistory)
    {
        rc = persistHistory();
    }
    if (mInFlight.active && mInFlight.timestamp > nowSec)
    {
        mInFlight.timestamp = nowSec;
        const int infltRc = persistInFlight();
        if (rc == 0)
        {
            rc = infltRc;
        }
    }
    return rc;
}

int DeliveryLedger::beginDelivery(DeliveryKind kind, float requestedUnits, float startReservoirUnits, time_t timestamp)
{
    if (!std::isfinite(requestedUnits) || requestedUnits <= 0.0f || !std::isfinite(startReservoirUnits) ||
        startReservoirUnits < 0.0f)
    {
        LOG_ERR("Invalid beginDelivery parameters");
        return -EINVAL;
    }
    if (!isDeliveredTotalValid())
    {
        LOG_ERR("Cannot begin a delivery without the history");
        return -EIO;
    }
    if (timestamp <= 0 || mInFlight.active)
    {
        LOG_ERR("Cannot begin delivery (ts=%lld active=%d)", static_cast<long long>(timestamp), mInFlight.active);
        return -EBUSY;
    }

    if (bolusId(mNextDeliveryId) == 0U)
    {
        ++mNextDeliveryId;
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
    if (!isDeliveredTotalValid())
    {
        LOG_ERR("Keeping the delivery in-flight until the history is available");
        return -EIO;
    }

    const DeliveryKind kind = mInFlight.kind;
    const uint32_t committedDeliveryId = mInFlight.deliveryId;
    const float confirmedUnits = std::max(finalDeliveredUnits, mInFlight.reportedDeliveredUnits);

    // Flush any completed local day's totals before accumulating today's delivery
    (void)checkDailyRollover(timestamp);

    // 1. Persist history FIRST so power loss cannot erase a completed bolus
    if (committedDeliveryId != mLastCommittedDeliveryId)
    {
        if (confirmedUnits > 0.0f)
        {
            recordConfirmedDelivery(kind, confirmedUnits, timestamp);
        }
        mLastCommittedDeliveryId = committedDeliveryId;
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

    int logRc = 0;
    if (kind == DeliveryKind::BOLUS || aborted)
    {
        const LedgerEventType logType = aborted ? LedgerEventType::BOLUS_ABORTED : LedgerEventType::BOLUS_DELIVERED;
        const uint16_t bolusIdCode = bolusId(committedDeliveryId);
        logRc = appendLog(logType, confirmedUnits, bolusIdCode, timestamp);
    }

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
    // Without the history this would replace the insulin that is still in flash. The delivery stays pending.
    if (!mInFlight.active || !isDeliveredTotalValid())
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

    // Apply local day rollover before accumulating recovered units so day-2 deliveries stay on day 2
    (void)checkDailyRollover(effectiveTs);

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

int DeliveryLedger::saveLatchedFaults(uint8_t faultMask)
{
    if ((faultMask & ~FaultLockoutFlags::PERSISTED_MASK) != 0U)
    {
        LOG_ERR("Rejecting invalid latched fault mask (0x%02x)", static_cast<unsigned>(faultMask));
        return -EINVAL;
    }

    const FaultLockoutBlob blob{faultMask};
    const int rc = writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), KEY_FAULTS, blob);
    if (rc != 0)
    {
        return rc;
    }
    mLatchedFaultMask = faultMask;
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
    // Only a time offset can be negative (west of UTC)
    if (!std::isfinite(units) || (units < 0.0f && type != LedgerEventType::REFERENCE_TIME))
    {
        LOG_ERR("Invalid log entry units");
        return -EINVAL;
    }
    if (timestamp < 0)
    {
        LOG_ERR("Invalid log entry timestamp");
        return -EINVAL;
    }
    if (mLogLoadIncomplete)
    {
        loadLogPages();
        if (mLogLoadIncomplete)
        {
            LOG_ERR("Refusing log append while unreadable log page makes newest sequence uncertain");
            return -EIO;
        }
    }

    if (mActiveLogPageCount >= LOG_PAGE_ENTRIES)
    {
        mActiveLogPageIdx = static_cast<uint8_t>((mActiveLogPageIdx + 1U) % LOG_PAGE_COUNT);
        if (mLogPageMeta[mActiveLogPageIdx].valid)
        {
            mPhysicalLogCount = (mPhysicalLogCount >= mLogPageMeta[mActiveLogPageIdx].count)
                                    ? (mPhysicalLogCount - mLogPageMeta[mActiveLogPageIdx].count)
                                    : 0U;
        }
        mLogPageMeta[mActiveLogPageIdx] = {};
        mActiveLogPage = {};
        mActiveLogPageCount = 0U;
        if (mReadCachePageIdx == mActiveLogPageIdx)
        {
            mReadCachePageIdx = static_cast<uint8_t>(LOG_PAGE_COUNT);
        }
    }

    LedgerLogEntry entry{};
    entry.sequence = mNextSequence;
    entry.timestamp = static_cast<int64_t>(timestamp);
    entry.units = units;
    entry.code = code;
    entry.type = type;

    if (mActiveLogPageCount == 0U)
    {
        mLogPageMeta[mActiveLogPageIdx].firstSequence = entry.sequence;
        mLogPageMeta[mActiveLogPageIdx].valid = true;
    }

    mActiveLogPage[mActiveLogPageCount] = entry;
    ++mActiveLogPageCount;
    mLogPageMeta[mActiveLogPageIdx].count = mActiveLogPageCount;
    ++mPhysicalLogCount;
    ++mNextSequence;

    return persistActiveLogPage();
}

bool DeliveryLedger::loadPageIntoReadCache(uint8_t pageIdx) const
{
    if (pageIdx >= LOG_PAGE_COUNT || !mLogPageMeta[pageIdx].valid)
    {
        return false;
    }
    if (mReadCachePageIdx == pageIdx)
    {
        return true;
    }

    char key[8] = {};
    formatLogPageKey(pageIdx, key, sizeof(key));
    size_t pageLen = 0U;
    auto *pageBlob = reinterpret_cast<VersionedBlob<LogPageBlob> *>(mScratch);
    const int rc = mStorage.read(key, pageBlob, sizeof(VersionedBlob<LogPageBlob>), pageLen);
    if (rc != 0 || pageLen != sizeof(VersionedBlob<LogPageBlob>) || pageBlob->magic != LEDGER_MAGIC ||
        pageBlob->version != LEDGER_VERSION || pageBlob->payload.pageIndex != pageIdx)
    {
        LOG_ERR("Failed reading log page %s (rc=%d)", key, rc);
        return false;
    }

    mReadCachePage = pageBlob->payload.entries;
    mReadCachePageIdx = pageIdx;
    return true;
}

void DeliveryLedger::collectOrderedLogPages(std::array<uint8_t, LOG_PAGE_COUNT> &outOrder, size_t &outPageCount) const
{
    outPageCount = 0U;
    for (size_t p = 0U; p < LOG_PAGE_COUNT; ++p)
    {
        if (!mLogPageMeta[p].valid || mLogPageMeta[p].count == 0U)
        {
            continue;
        }
        size_t insertPos = outPageCount;
        while (insertPos > 0U && mLogPageMeta[outOrder[insertPos - 1U]].firstSequence > mLogPageMeta[p].firstSequence)
        {
            outOrder[insertPos] = outOrder[insertPos - 1U];
            --insertPos;
        }
        outOrder[insertPos] = static_cast<uint8_t>(p);
        ++outPageCount;
    }
}

bool DeliveryLedger::readLogEntryFromPage(uint8_t pageIdx, size_t offset, LedgerLogEntry &outEntry) const
{
    if (pageIdx >= LOG_PAGE_COUNT || !mLogPageMeta[pageIdx].valid || offset >= mLogPageMeta[pageIdx].count ||
        offset >= LOG_PAGE_ENTRIES)
    {
        return false;
    }
    if (pageIdx == mActiveLogPageIdx)
    {
        outEntry = mActiveLogPage[offset];
        return true;
    }
    if (!loadPageIntoReadCache(pageIdx))
    {
        return false;
    }
    outEntry = mReadCachePage[offset];
    return true;
}

uint32_t DeliveryLedger::getOldestLogSequence() const
{
    const size_t logicalCount = getLogCount();
    if (logicalCount == 0U)
    {
        return 0U;
    }

    std::array<uint8_t, LOG_PAGE_COUNT> order{};
    size_t pageCount = 0U;
    collectOrderedLogPages(order, pageCount);

    size_t skip = (mPhysicalLogCount > MAX_LOG_ENTRIES) ? (mPhysicalLogCount - MAX_LOG_ENTRIES) : 0U;
    for (size_t i = 0U; i < pageCount; ++i)
    {
        const LogPageMeta &meta = mLogPageMeta[order[i]];
        if (skip >= meta.count)
        {
            skip -= meta.count;
            continue;
        }
        return meta.firstSequence + static_cast<uint32_t>(skip);
    }
    return 0U;
}

bool DeliveryLedger::hasLogGaps() const
{
    std::array<uint8_t, LOG_PAGE_COUNT> order{};
    size_t pageCount = 0U;
    collectOrderedLogPages(order, pageCount);

    size_t skip = (mPhysicalLogCount > MAX_LOG_ENTRIES) ? (mPhysicalLogCount - MAX_LOG_ENTRIES) : 0U;
    uint32_t expectedNextSeq = 0U;
    for (size_t i = 0U; i < pageCount; ++i)
    {
        const LogPageMeta &meta = mLogPageMeta[order[i]];
        if (skip >= meta.count)
        {
            skip -= meta.count;
            continue;
        }
        const uint32_t startSeq = meta.firstSequence + static_cast<uint32_t>(skip);
        skip = 0U;
        if (expectedNextSeq != 0U && startSeq != expectedNextSeq)
        {
            return true;
        }
        expectedNextSeq = meta.firstSequence + static_cast<uint32_t>(meta.count);
    }
    return false;
}

bool DeliveryLedger::getLogEntry(size_t indexFromOldest, LedgerLogEntry &outEntry) const
{
    const size_t logicalCount = getLogCount();
    if (indexFromOldest >= logicalCount || logicalCount == 0U)
    {
        return false;
    }

    std::array<uint8_t, LOG_PAGE_COUNT> order{};
    size_t pageCount = 0U;
    collectOrderedLogPages(order, pageCount);

    size_t targetOffset =
        ((mPhysicalLogCount > MAX_LOG_ENTRIES) ? (mPhysicalLogCount - MAX_LOG_ENTRIES) : 0U) + indexFromOldest;
    for (size_t i = 0U; i < pageCount; ++i)
    {
        const uint8_t pageIdx = order[i];
        const LogPageMeta &meta = mLogPageMeta[pageIdx];
        if (targetOffset >= meta.count)
        {
            targetOffset -= meta.count;
            continue;
        }
        return readLogEntryFromPage(pageIdx, targetOffset, outEntry);
    }
    return false;
}

bool DeliveryLedger::readLogPageBySequence(uint32_t minSequence, LedgerLogEntry *outEntries, size_t maxEntries,
                                           size_t &outCount, bool *outGapDetected) const
{
    outCount = 0U;
    if (outGapDetected != nullptr)
    {
        *outGapDetected = false;
    }
    if (outEntries == nullptr || maxEntries == 0U)
    {
        return false;
    }

    const size_t logicalCount = getLogCount();
    if (logicalCount == 0U)
    {
        return true;
    }

    std::array<uint8_t, LOG_PAGE_COUNT> order{};
    size_t pageCount = 0U;
    collectOrderedLogPages(order, pageCount);

    size_t skip = (mPhysicalLogCount > MAX_LOG_ENTRIES) ? (mPhysicalLogCount - MAX_LOG_ENTRIES) : 0U;
    uint32_t expectedNextSeq = 0U;

    for (size_t i = 0U; i < pageCount && outCount < maxEntries; ++i)
    {
        const uint8_t pageIdx = order[i];
        const LogPageMeta &meta = mLogPageMeta[pageIdx];
        if (skip >= meta.count)
        {
            skip -= meta.count;
            continue;
        }

        const size_t startOffset = skip;
        skip = 0U;
        const uint32_t pageLastSeq = meta.firstSequence + static_cast<uint32_t>(meta.count) - 1U;
        if (pageLastSeq < minSequence)
        {
            continue;
        }

        const size_t seqOffset =
            (minSequence > meta.firstSequence) ? static_cast<size_t>(minSequence - meta.firstSequence) : 0U;
        const size_t beginOffset = (seqOffset > startOffset) ? seqOffset : startOffset;

        for (size_t off = beginOffset; off < meta.count && outCount < maxEntries; ++off)
        {
            LedgerLogEntry entry{};
            if (!readLogEntryFromPage(pageIdx, off, entry))
            {
                return false;
            }
            if (expectedNextSeq != 0U && entry.sequence != expectedNextSeq && outGapDetected != nullptr)
            {
                *outGapDetected = true;
            }
            expectedNextSeq = entry.sequence + 1U;
            outEntries[outCount] = entry;
            ++outCount;
        }
    }
    return true;
}

int DeliveryLedger::checkDailyRollover(time_t now)
{
    if (now <= 0 || !mClockTrusted || !mTimeZone.isValid() || !isDeliveredTotalValid())
    {
        return 0;
    }

    const TimeZone zone = mTimeZone.zone();
    const int32_t localDay = local_time::dayNumber(zone, now);
    if (mCurrentLocalDay < 0)
    {
        mCurrentLocalDay = localDay;
        return 0;
    }
    if (localDay <= mCurrentLocalDay)
    {
        return 0;
    }

    int rc = 0;
    if (mDailyBolusUnits > 0.0f || mDailyBasalUnits > 0.0f)
    {
        // Never later than now, also when the offset changed since that midnight
        const int64_t localMidnight = (static_cast<int64_t>(mCurrentLocalDay) + 1) * SECONDS_PER_DAY;
        const time_t endOfDayTs =
            std::min(static_cast<time_t>(localMidnight - local_time::offsetSeconds(zone, now) - 1), now);
        const int bolusRc =
            appendLog(LedgerEventType::DAILY_TOTAL, mDailyBolusUnits, DailyTotalCode::BOLUS, endOfDayTs);
        const int basalRc =
            appendLog(LedgerEventType::DAILY_TOTAL, mDailyBasalUnits, DailyTotalCode::BASAL, endOfDayTs);
        rc = (bolusRc != 0) ? bolusRc : basalRc;
    }

    mCurrentLocalDay = localDay;
    mDayIncomplete = false;
    mDailyBolusUnits = 0.0f;
    mDailyBasalUnits = 0.0f;
    const int histRc = persistHistory();
    return (rc != 0) ? rc : histRc;
}

bool DeliveryLedger::isDeliveredTotalValid() const
{
    return !mStorageInitFailed && (mCorruptKeysMask & CORRUPT_HISTORY) == 0U;
}

void DeliveryLedger::restartDayAfterClockCorrection(time_t now)
{
    if (now <= 0)
    {
        return;
    }
    if (!isDeliveredTotalValid())
    {
        mClockConfirmationMissed = true; // Done when the history is back
        return;
    }
    const int32_t localDay = local_time::dayNumber(mTimeZone.zone(), now);
    if (localDay < mCurrentLocalDay)
    {
        mCurrentLocalDay = localDay; // Otherwise the total would keep running until the wrong date is reached
        (void)persistHistory();
    }
}

int DeliveryLedger::setTimeZoneSetting(const TimeZoneSetting &setting)
{
    if (setting.source != TimeZoneSource::NOT_SET && !setting.isValid())
    {
        LOG_ERR("Refusing an invalid time zone");
        return -EINVAL;
    }
    TimeZoneBlob blob{};
    if (setting.source == TimeZoneSource::PLACE)
    {
        (void)std::strncpy(blob.placeName.data(), TIME_ZONE_PLACES[setting.placeIndex].name,
                           blob.placeName.size() - 1U);
    }
    blob.standardOffsetMinutes = setting.offsets.standardOffsetMinutes;
    blob.dstOffsetMinutes = setting.offsets.dstOffsetMinutes;
    blob.source = setting.source;
    blob.confirmPhoneZone = setting.confirmPhoneZone ? 1U : 0U;
    const int rc = writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), KEY_TIME_ZONE, blob);
    if (rc != 0)
    {
        LOG_ERR("Failed to save the time zone: %d", rc);
        return rc;
    }
    const bool firstZone = !mTimeZone.isValid() && setting.isValid();
    mTimeZone = setting;
    if (firstZone && mCurrentLocalDay >= 0 && mDailyBolusUnits <= 0.0f && mDailyBasalUnits <= 0.0f)
    {
        // Older firmware counted UTC days. That date can be a day ahead of the local one.
        mCurrentLocalDay = -1;
        (void)persistHistory();
    }
    return 0;
}

int DeliveryLedger::saveTherapyStopped(bool stopped)
{
    const int rc = writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), KEY_THERAPY_STOPPED,
                                           TherapyStateBlob{stopped ? THERAPY_STOPPED_CODE : THERAPY_RUNNING_CODE});
    mTherapyStopSaved = stopped && rc == 0;
    if (rc == 0)
    {
        mTherapyStopped = stopped;
    }
    return rc;
}

void DeliveryLedger::loadTherapyStopped()
{
    TherapyStateBlob blob{};
    const BlobStatus status = readVersionedFromScratch(mStorage, mScratch, sizeof(mScratch), KEY_THERAPY_STOPPED, blob);
    // Stopped if it cannot be read or is damaged: only the user may start the insulin again
    const bool isRunning = (status == BlobStatus::NOT_FOUND) || // Never stopped
                           (status == BlobStatus::OK && blob.code == THERAPY_RUNNING_CODE);
    mTherapyStopped = !isRunning;
    mTherapyStopSaved = status == BlobStatus::OK && blob.code == THERAPY_STOPPED_CODE;
}

void DeliveryLedger::loadTimeZone()
{
    TimeZoneBlob blob{};
    const BlobStatus status = readVersionedFromScratch(mStorage, mScratch, sizeof(mScratch), KEY_TIME_ZONE, blob);
    if (status == BlobStatus::NOT_FOUND)
    {
        return;
    }

    // Anything that cannot be used counts as not set: delivery then waits until the user chooses a time zone again
    mTimeZone = TimeZoneSetting{};
    if (status != BlobStatus::OK)
    {
        return;
    }
    TimeZoneSetting loaded{};
    loaded.source = blob.source;
    loaded.offsets = PhoneTimeZone{blob.standardOffsetMinutes, blob.dstOffsetMinutes};
    loaded.confirmPhoneZone = blob.confirmPhoneZone != 0U;
    if (loaded.source == TimeZoneSource::PLACE)
    {
        blob.placeName.back() = '\0';
        size_t index = 0U;
        while (index < TIME_ZONE_PLACES.size() && std::strcmp(TIME_ZONE_PLACES[index].name, blob.placeName.data()) != 0)
        {
            ++index;
        }
        loaded.placeIndex = static_cast<uint8_t>(index); // Not in the list any more: not valid
    }
    if (loaded.isValid())
    {
        mTimeZone = loaded;
    }
    else
    {
        LOG_WRN("Stored time zone cannot be used");
        mTimeZone.confirmPhoneZone = loaded.confirmPhoneZone;
    }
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
        mDailyBasalUnits += units;
        mDeliveredBasalUnits += static_cast<double>(units);
    }
    else
    {
        if (mBolusCount == MAX_RECENT_BOLUSES)
        {
            // Fold evicted bolus into 15-min bucket only if <1 h old so old boluses never evict recent basal buckets
            const DeliveryRecord &evicted = mRecentBoluses[mBolusHead];
            const int64_t tsSec = static_cast<int64_t>(timestamp);
            if (std::isfinite(evicted.units) && evicted.units > 0.0f && evicted.timestamp > 0 &&
                evicted.timestamp >= (tsSec - ONE_HOUR_SECONDS))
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
        mDailyBolusUnits += units;
        mDeliveredBolusUnits += static_cast<double>(units);
    }

    mTotalConfirmedUnits += units;
}

int DeliveryLedger::persistHistory()
{
    if (!isDeliveredTotalValid())
    {
        LOG_ERR("Not overwriting a history that could not be read");
        return -EIO;
    }
    auto *blob = reinterpret_cast<VersionedBlob<HistoryBlob> *>(mScratch);
    blob->magic = LEDGER_MAGIC;
    blob->version = LEDGER_VERSION;
    blob->reserved = mDayIncomplete ? HISTORY_DAY_INCOMPLETE : 0U;
    blob->payload.totalConfirmedUnits = mTotalConfirmedUnits;
    blob->payload.nextDeliveryId = mNextDeliveryId;
    blob->payload.lastCommittedDeliveryId = mLastCommittedDeliveryId;
    blob->payload.currentLocalDay = mCurrentLocalDay;
    blob->payload.dailyBolusUnits = mDailyBolusUnits;
    blob->payload.dailyBasalUnits = mDailyBasalUnits;
    blob->payload.deliveredBolusUnits = mDeliveredBolusUnits;
    blob->payload.deliveredBasalUnits = mDeliveredBasalUnits;
    blob->payload.appliedShiftSec = mAppliedShiftSec;
    blob->payload.appliedShiftCheck = ~mAppliedShiftSec;
    blob->payload.bolusHead = static_cast<uint16_t>(mBolusHead);
    blob->payload.bolusCount = static_cast<uint16_t>(mBolusCount);
    blob->payload.basalHead = static_cast<uint16_t>(mBasalBucketHead);
    blob->payload.basalCount = static_cast<uint16_t>(mBasalBucketCount);
    blob->payload.boluses = mRecentBoluses;
    blob->payload.basalBuckets = mBasalBuckets;
    return mStorage.write(KEY_HISTORY, blob, sizeof(VersionedBlob<HistoryBlob>));
}

int DeliveryLedger::persistActiveLogPage()
{
    if (mActiveLogPageIdx >= LOG_PAGE_COUNT || mActiveLogPageCount == 0U || mActiveLogPageCount > LOG_PAGE_ENTRIES)
    {
        return -EINVAL;
    }

    char key[8] = {};
    formatLogPageKey(mActiveLogPageIdx, key, sizeof(key));

    auto *blob = reinterpret_cast<VersionedBlob<LogPageBlob> *>(mScratch);
    blob->magic = LEDGER_MAGIC;
    blob->version = LEDGER_VERSION;
    blob->reserved = 0U;
    blob->payload.firstSequence = mLogPageMeta[mActiveLogPageIdx].firstSequence;
    blob->payload.count = mActiveLogPageCount;
    blob->payload.pageIndex = mActiveLogPageIdx;
    blob->payload.entries = mActiveLogPage;
    return mStorage.write(key, blob, sizeof(VersionedBlob<LogPageBlob>));
}

int DeliveryLedger::persistInFlight()
{
    return writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), KEY_INFLIGHT, mInFlight);
}
