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
    constexpr uint32_t LEDGER_MAGIC = 0x49424C44U; // "IBLD"
    constexpr uint16_t LEDGER_VERSION = 1U;
    constexpr float HALL_DISCREPANCY_TOLERANCE_U = 0.05f;
    constexpr int64_t SECONDS_PER_DAY = 86400;

    constexpr uint32_t logPageKey(uint8_t pageIdx)
    {
        return StorageKey::LOG_PAGE_BASE + static_cast<uint32_t>(pageIdx);
    }

    constexpr uint8_t CORRUPT_LIMITS = 1U << 0;
    constexpr uint8_t CORRUPT_BASAL = 1U << 1;
    constexpr uint8_t CORRUPT_PLUNGER = 1U << 2;
    constexpr uint8_t CORRUPT_INFLIGHT = 1U << 3;
    constexpr uint8_t CORRUPT_HISTORY = 1U << 4;
    constexpr uint8_t CORRUPT_FAULTS = 1U << 5;
    constexpr uint8_t CORRUPT_LOG_PAGES = 1U << 6;
    constexpr uint8_t CORRUPT_ALL = CORRUPT_LIMITS | CORRUPT_BASAL | CORRUPT_PLUNGER | CORRUPT_INFLIGHT |
                                    CORRUPT_HISTORY | CORRUPT_FAULTS | CORRUPT_LOG_PAGES;
    constexpr uint16_t HISTORY_DAY_INCOMPLETE = 1U;        ///< In the reserved field of the history blob.
    constexpr uint16_t HISTORY_DAY_DATE_TIME_CHANGED = 2U; ///< In the reserved field of the history blob.
    constexpr int64_t ONE_HOUR_SECONDS = 3600;

    struct FaultLockoutBlob
    {
        uint8_t latchedFaultMask{FaultLockoutFlags::NONE};
    };

    template <typename T> struct VersionedBlob
    {
        uint32_t magic;
        uint16_t version;
        uint16_t reserved;
        T payload;
    };

    struct BasalRecord
    {
        BasalProfileTemplates templates{};
        uint32_t historySequence{0U}; ///< Sequence of the first block group awaiting durable acknowledgement.
        uint32_t historyMask{0U};     ///< Configured profiles awaiting block groups.
    };

    bool clampBasalProfile(BasalProfile &profile, float maxRate)
    {
        bool changed = false;
        for (size_t i = 0; i < profile.segmentCount && i < profile.segments.size(); ++i)
        {
            auto &segment = profile.segments[i];
            if (segment.rateUph > maxRate)
            {
                segment.rateUph = maxRate;
                changed = true;
            }
        }
        return changed;
    }

    struct HistoryBlob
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
        uint32_t pageOrder;
        uint16_t count;
        uint16_t pageIndex;
        std::array<LedgerLogEntry, DeliveryLedger::LOG_PAGE_ENTRIES> entries;
    };

    struct LogSeqFloorBlob
    {
        uint32_t nextSequence;
    };

    template <typename T>
    int writeVersionedToScratch(IStorage &storage, uint8_t *scratch, size_t scratchSize, uint32_t key, const T &payload)
    {
        if (scratch == nullptr || sizeof(VersionedBlob<T>) > scratchSize)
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

    template <typename StatusEnum>
    StatusEnum readBlob(IStorage &storage, uint8_t *scratch, size_t capacity, uint32_t key, size_t &actualLen)
    {
        const int rc = storage.read(key, scratch, capacity, actualLen);
        if (rc == -ENOENT)
        {
            return StatusEnum::NOT_FOUND;
        }
        if (rc == -EILSEQ || rc == -ENOSPC)
        {
            LOG_ERR("Damaged blob for key 0x%x (rc=%d len=%zu)", static_cast<unsigned>(key), rc, actualLen);
            return StatusEnum::CORRUPT;
        }
        if (rc != 0)
        {
            LOG_ERR("Storage read failed for key 0x%x (rc=%d)", static_cast<unsigned>(key), rc);
            return StatusEnum::READ_FAILED;
        }
        return StatusEnum::OK;
    }

    template <typename T, typename StatusEnum>
    StatusEnum readVersionedFromScratch(IStorage &storage, uint8_t *scratch, size_t scratchSize, uint32_t key,
                                        T &outPayload)
    {
        if (scratch == nullptr || sizeof(VersionedBlob<T>) > scratchSize)
        {
            return StatusEnum::CORRUPT;
        }
        size_t actualLen = 0U;
        const auto status = readBlob<StatusEnum>(storage, scratch, sizeof(VersionedBlob<T>), key, actualLen);
        if (status != StatusEnum::OK)
        {
            return status;
        }
        if (actualLen != sizeof(VersionedBlob<T>))
        {
            LOG_ERR("Unexpected blob length for key 0x%x (len=%zu expected=%zu)", static_cast<unsigned>(key), actualLen,
                    sizeof(VersionedBlob<T>));
            return StatusEnum::CORRUPT;
        }
        const auto *blob = reinterpret_cast<const VersionedBlob<T> *>(scratch);
        if (blob->magic != LEDGER_MAGIC || blob->version != LEDGER_VERSION)
        {
            LOG_ERR("Corrupted or incompatible blob for key 0x%x (version=%u)", static_cast<unsigned>(key),
                    static_cast<unsigned>(blob->version));
            return StatusEnum::CORRUPT;
        }
        outPayload = blob->payload;
        return StatusEnum::OK;
    }
} // namespace

DeliveryLedger::DeliveryLedger(IStorage &storage) : mStorage(storage)
{
    static_assert(sizeof(VersionedBlob<SafetyLimits>) <= SCRATCH_BUFFER_BYTES, "SafetyLimits exceeds scratch");
    static_assert(sizeof(VersionedBlob<BasalRecord>) <= SCRATCH_BUFFER_BYTES, "BasalProfileTemplates exceeds scratch");
    static_assert(sizeof(VersionedBlob<PlungerState>) <= SCRATCH_BUFFER_BYTES, "PlungerState exceeds scratch");
    static_assert(sizeof(VersionedBlob<InFlightDelivery>) <= SCRATCH_BUFFER_BYTES, "InFlight exceeds scratch");
    static_assert(sizeof(VersionedBlob<TimeZoneBlob>) <= SCRATCH_BUFFER_BYTES, "TimeZoneBlob exceeds scratch");
    static_assert(sizeof(VersionedBlob<HistoryBlob>) <= SCRATCH_BUFFER_BYTES, "HistoryBlob exceeds scratch");
    static_assert(sizeof(VersionedBlob<LogPageBlob>) <= SCRATCH_BUFFER_BYTES, "LogPageBlob exceeds scratch");
    static_assert(sizeof(VersionedBlob<FaultLockoutBlob>) <= SCRATCH_BUFFER_BYTES, "FaultLockoutBlob exceeds scratch");
    static_assert(SCRATCH_BUFFER_BYTES <= IStorage::MAX_BLOB_BYTES, "Scratch exceeds storage limit");

    mBasalTemplates.activeTemplate = BasalProfileTemplates::DEFAULT_TEMPLATE_NUMBER;
    mBasalTemplates.slot(BasalProfileTemplates::DEFAULT_TEMPLATE_NUMBER).segmentCount = 1U;
    mBasalTemplates.slot(BasalProfileTemplates::DEFAULT_TEMPLATE_NUMBER).segments[0] = BasalSegment{0U, 0.0f};
}

int DeliveryLedger::init()
{
    const int rc = mStorage.init();
    if (rc != 0)
    {
        mStorageInitFailed = true;
        mCorruptKeysMask = CORRUPT_ALL;
        mLogLoadIncomplete = true;
        mTherapyStopped = true;
        mTherapyStopSaved = false;
        LOG_ERR("DeliveryLedger storage init failed: %d", rc);
        return rc;
    }

    mStorageInitFailed = false;
    mBasalTemplateRevision = 1U;
    return loadAllState();
}

int DeliveryLedger::loadAllState()
{
    mCorruptKeysMask = 0U;
    mBasalProfileClampedOnInit = false;
    mBasalClampUnsavedMask = 0U;

    const BlobStatus limitsStatus = loadLimits();
    if (limitsStatus != BlobStatus::OK && limitsStatus != BlobStatus::NOT_FOUND)
    {
        mCorruptKeysMask |= CORRUPT_LIMITS;
    }

    const BlobStatus plungerStatus = loadPlunger();
    if (plungerStatus != BlobStatus::OK && plungerStatus != BlobStatus::NOT_FOUND)
    {
        mCorruptKeysMask |= CORRUPT_PLUNGER;
    }

    const BlobStatus inFlightStatus = loadInFlight();
    if (inFlightStatus != BlobStatus::OK && inFlightStatus != BlobStatus::NOT_FOUND)
    {
        mCorruptKeysMask |= CORRUPT_INFLIGHT;
    }

    loadTimeZone();
    loadTherapyStopped();

    const BlobStatus historyStatus = loadHistory();
    if (historyStatus != BlobStatus::OK && historyStatus != BlobStatus::NOT_FOUND)
    {
        mCorruptKeysMask |= CORRUPT_HISTORY;
    }

    loadLogPages();
    if (mLogPagesCorrupt)
    {
        mCorruptKeysMask |= CORRUPT_LOG_PAGES;
    }
    // Load the newest log sequence before a boot clamp reserves its history group.
    const BlobStatus basalStatus = loadBasal();
    if (basalStatus != BlobStatus::OK && basalStatus != BlobStatus::NOT_FOUND)
    {
        mCorruptKeysMask |= CORRUPT_BASAL;
    }

    const BlobStatus faultsStatus = loadFaults();
    if (faultsStatus != BlobStatus::OK && faultsStatus != BlobStatus::NOT_FOUND)
    {
        mCorruptKeysMask |= CORRUPT_FAULTS;
    }

    keepNextDeliveryIdAfterInFlight();
    return (mCorruptKeysMask != 0U) ? -EIO : 0;
}

DeliveryLedger::BlobStatus DeliveryLedger::loadLimits()
{
    SafetyLimits loaded{};
    const BlobStatus status = readVersionedFromScratch<SafetyLimits, BlobStatus>(mStorage, mScratch, sizeof(mScratch),
                                                                                 StorageKey::LIMITS, loaded);
    if (status != BlobStatus::OK)
    {
        return status;
    }
    if (!loaded.isValid())
    {
        LOG_ERR("Stored safety limits failed validation");
        return BlobStatus::CORRUPT;
    }
    mLimits = loaded;
    return BlobStatus::OK;
}

DeliveryLedger::BlobStatus DeliveryLedger::loadBasal()
{
    using BasalBlob = VersionedBlob<BasalRecord>;
    size_t actualLen = 0U;
    const auto status = readBlob<BlobStatus>(mStorage, mScratch, sizeof(BasalBlob), StorageKey::BASAL, actualLen);
    if (status != BlobStatus::OK)
    {
        return status;
    }
    if (actualLen == sizeof(VersionedBlob<BasalProfile>))
    {
        const auto *legacy = reinterpret_cast<const VersionedBlob<BasalProfile> *>(mScratch);
        if (legacy->magic != LEDGER_MAGIC || legacy->version != LEDGER_VERSION ||
            !legacy->payload.isValid(SafetyLimits::HARD_MAX_BASAL_RATE_UPH))
        {
            LOG_ERR("Invalid legacy basal profile");
            return BlobStatus::CORRUPT;
        }
        // The next BASAL commit writes the new format.
        mBasalTemplates.profiles.fill(BasalProfile{});
        mBasalTemplates.activeTemplate = BasalProfileTemplates::DEFAULT_TEMPLATE_NUMBER;
        mBasalTemplates.slot(mBasalTemplates.activeTemplate) = legacy->payload;
        mBasalHistoryMask = 0U;
        mBasalHistorySequence = 0U;
    }
    else
    {
        const auto *previous = reinterpret_cast<const VersionedBlob<BasalProfileTemplates> *>(mScratch);
        const auto *current = reinterpret_cast<const BasalBlob *>(mScratch);
        if ((actualLen != sizeof(BasalBlob) && actualLen != sizeof(*previous)) || previous->magic != LEDGER_MAGIC ||
            previous->version != LEDGER_VERSION)
        {
            LOG_ERR("Invalid basal template record (len=%zu)", actualLen);
            return BlobStatus::CORRUPT;
        }
        const bool hasHistory = actualLen == sizeof(BasalBlob);
        const auto &loaded = hasHistory ? current->payload.templates : previous->payload;
        const uint32_t mask = hasHistory ? current->payload.historyMask : 0U;
        if (!BasalProfileTemplates::isValidTemplateNumber(loaded.activeTemplate) ||
            loaded.activeProfile().segmentCount == 0U)
        {
            LOG_ERR("Stored basal templates have an invalid active selection");
            return BlobStatus::CORRUPT;
        }
        if ((mask & loaded.configuredMask()) != mask)
        {
            LOG_ERR("Basal history references an unconfigured template");
            return BlobStatus::CORRUPT;
        }
        for (const auto &profile : loaded.profiles)
        {
            if (profile.segmentCount > 0U && !profile.isValid(SafetyLimits::HARD_MAX_BASAL_RATE_UPH))
            {
                LOG_ERR("Stored basal template failed validation");
                return BlobStatus::CORRUPT;
            }
        }
        mBasalTemplates = loaded;
        mBasalHistoryMask = static_cast<uint8_t>(mask);
        mBasalHistorySequence = hasHistory ? current->payload.historySequence : 0U;
    }

    BasalProfile &active = mBasalTemplates.slot(mBasalTemplates.activeTemplate);
    if ((mCorruptKeysMask & CORRUPT_LIMITS) != 0U || !clampBasalProfile(active, mLimits.maxBasalRateUph))
    {
        return BlobStatus::OK;
    }

    LOG_WRN("Stored active basal profile exceeds maxBasalRateUph (%.2f); clamping only it at boot",
            static_cast<double>(mLimits.maxBasalRateUph));
    mBasalProfileClampedOnInit = true;
    const uint8_t activeMask = BasalProfileTemplates::maskFor(mBasalTemplates.activeTemplate);
    const int rc = commitBasalTemplates(mBasalTemplates, activeMask, true, nullptr);
    return (rc == 0 || (mBasalClampUnsavedMask & activeMask) != 0U) ? BlobStatus::OK : BlobStatus::READ_FAILED;
}

DeliveryLedger::BlobStatus DeliveryLedger::loadPlunger()
{
    PlungerState loaded{};
    const BlobStatus status = readVersionedFromScratch<PlungerState, BlobStatus>(mStorage, mScratch, sizeof(mScratch),
                                                                                 StorageKey::PLUNGER, loaded);
    if (status != BlobStatus::OK)
    {
        return status;
    }
    if (!std::isfinite(loaded.reservoirUnits) || loaded.reservoirUnits < 0.0f)
    {
        LOG_ERR("Stored plunger state failed validation");
        return BlobStatus::CORRUPT;
    }
    mPlungerState = loaded;
    return BlobStatus::OK;
}

DeliveryLedger::BlobStatus DeliveryLedger::loadInFlight()
{
    InFlightDelivery loaded{};
    const BlobStatus status = readVersionedFromScratch<InFlightDelivery, BlobStatus>(
        mStorage, mScratch, sizeof(mScratch), StorageKey::INFLIGHT, loaded);
    if (status != BlobStatus::OK)
    {
        return status;
    }
    if (!std::isfinite(loaded.requestedUnits) || !std::isfinite(loaded.reportedDeliveredUnits) ||
        !std::isfinite(loaded.startReservoirUnits))
    {
        LOG_ERR("Stored in-flight delivery failed validation");
        return BlobStatus::CORRUPT;
    }
    mInFlight = loaded;
    return BlobStatus::OK;
}

DeliveryLedger::BlobStatus DeliveryLedger::loadFaults()
{
    FaultLockoutBlob loaded{};
    const BlobStatus status = readVersionedFromScratch<FaultLockoutBlob, BlobStatus>(
        mStorage, mScratch, sizeof(mScratch), StorageKey::FAULTS, loaded);
    if (status != BlobStatus::OK)
    {
        return status;
    }
    if ((loaded.latchedFaultMask & ~FaultLockoutFlags::PERSISTED_MASK) != 0U)
    {
        LOG_ERR("Stored latched fault mask invalid (0x%02x)", static_cast<unsigned>(loaded.latchedFaultMask));
        return BlobStatus::CORRUPT;
    }
    mLatchedFaultMask = static_cast<uint8_t>(mLatchedFaultMask | loaded.latchedFaultMask);
    return BlobStatus::OK;
}

DeliveryLedger::BlobStatus DeliveryLedger::loadHistory()
{
    const BlobStatus shiftStatus = loadMissedShift();
    const BlobStatus historyStatus = readHistory();
    return finalizeLoadedHistory(shiftStatus, historyStatus);
}

DeliveryLedger::BlobStatus DeliveryLedger::finalizeLoadedHistory(BlobStatus shiftStatus, BlobStatus historyStatus)
{
    if (historyStatus != BlobStatus::OK && historyStatus != BlobStatus::NOT_FOUND)
    {
        return historyStatus;
    }
    if (shiftStatus != BlobStatus::OK && shiftStatus != BlobStatus::NOT_FOUND)
    {
        return shiftStatus; // The age of the insulin is not known
    }
    if (historyStatus == BlobStatus::NOT_FOUND)
    {
        mAppliedShiftSec = mMissedShiftSec; // Nothing to move: never apply it to later insulin
        mUnsavedShiftSec = 0;
        return BlobStatus::NOT_FOUND;
    }
    if (mMissedShiftStored && mAppliedShiftDamaged)
    {
        LOG_ERR("Damaged applied clock correction: the age of the insulin is not known");
        return BlobStatus::CORRUPT;
    }
    if (!mMissedShiftStored && (mAppliedShiftSec != 0 || mAppliedShiftDamaged))
    {
        // Without a total nothing is missing: the total was lost or this field is damaged. Keep the timestamps.
        LOG_ERR("Ignoring an applied clock correction without a total");
        mAppliedShiftSec = 0;
        if (persistHistory() != 0)
        {
            return BlobStatus::READ_FAILED;
        }
    }
    return (applyMissedShift() == 0) ? BlobStatus::OK : BlobStatus::READ_FAILED;
}

DeliveryLedger::BlobStatus DeliveryLedger::loadMissedShift()
{
    mMissedShiftLoaded = false;
    mMissedShiftSec = 0;

    MissedShiftBlob loaded{};
    const BlobStatus status = readVersionedFromScratch<MissedShiftBlob, BlobStatus>(
        mStorage, mScratch, sizeof(mScratch), StorageKey::HISTORY_SHIFT, loaded);
    if (status == BlobStatus::READ_FAILED)
    {
        return BlobStatus::READ_FAILED;
    }
    if (status == BlobStatus::CORRUPT || (status == BlobStatus::OK && loaded.check != ~loaded.totalSec))
    {
        LOG_ERR("Damaged clock correction total");
        return BlobStatus::CORRUPT;
    }
    mMissedShiftSec = (status == BlobStatus::OK) ? loaded.totalSec : 0;
    mMissedShiftStored = (status == BlobStatus::OK);
    mMissedShiftLoaded = true;
    return status;
}

int DeliveryLedger::storeMissedShift(int64_t totalSec)
{
    const int rc = writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), StorageKey::HISTORY_SHIFT,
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
        mDayDateTimeChanged = true;
    }
    if (deltaSec != 0 || mAppliedShiftSec != mMissedShiftSec || mDayDateTimeChangedUnsaved)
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

DeliveryLedger::BlobStatus DeliveryLedger::readHistory()
{
    size_t histLen = 0U;
    const int rc = mStorage.read(StorageKey::HISTORY, mScratch, sizeof(VersionedBlob<HistoryBlob>), histLen);
    if (rc == -ENOENT)
    {
        return BlobStatus::NOT_FOUND;
    }
    if (rc == -EILSEQ || rc == -ENOSPC)
    {
        LOG_ERR("Damaged history blob in storage (rc=%d)", rc);
        return BlobStatus::CORRUPT;
    }
    if (rc != 0)
    {
        LOG_ERR("Failed reading history blob: %d", rc);
        return BlobStatus::READ_FAILED;
    }
    if (histLen != sizeof(VersionedBlob<HistoryBlob>))
    {
        LOG_ERR("Unexpected history blob size (%zu != %zu)", histLen, sizeof(VersionedBlob<HistoryBlob>));
        return BlobStatus::CORRUPT;
    }

    const auto *histBlob = reinterpret_cast<const VersionedBlob<HistoryBlob> *>(mScratch);
    const HistoryBlob &history = histBlob->payload;
    if (histBlob->magic != LEDGER_MAGIC || histBlob->version != LEDGER_VERSION ||
        history.bolusCount > MAX_RECENT_BOLUSES || history.bolusHead >= MAX_RECENT_BOLUSES ||
        history.basalCount > MAX_BASAL_BUCKETS || history.basalHead >= MAX_BASAL_BUCKETS ||
        !std::isfinite(history.totalConfirmedUnits) || history.totalConfirmedUnits < 0.0f ||
        !std::isfinite(history.dailyBolusUnits) || history.dailyBolusUnits < 0.0f ||
        !std::isfinite(history.dailyBasalUnits) || history.dailyBasalUnits < 0.0f || history.nextDeliveryId < 1U ||
        !std::isfinite(history.deliveredBolusUnits) || history.deliveredBolusUnits < 0.0 ||
        !std::isfinite(history.deliveredBasalUnits) || history.deliveredBasalUnits < 0.0)
    {
        LOG_ERR("Corrupted history blob in storage");
        return BlobStatus::CORRUPT;
    }

    mTotalConfirmedUnits = history.totalConfirmedUnits;
    mNextDeliveryId = history.nextDeliveryId;
    mLastCommittedDeliveryId = history.lastCommittedDeliveryId;
    mPersistedCommittedDeliveryId = history.lastCommittedDeliveryId;
    mCurrentLocalDay = history.currentLocalDay;
    mDayIncomplete = (histBlob->reserved & HISTORY_DAY_INCOMPLETE) != 0U;
    mDayDateTimeChanged = mDayDateTimeChanged || ((histBlob->reserved & HISTORY_DAY_DATE_TIME_CHANGED) != 0U);
    mAppliedShiftSec = history.appliedShiftSec;
    mAppliedShiftDamaged = (history.appliedShiftCheck != ~history.appliedShiftSec);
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
    return BlobStatus::OK;
}

void DeliveryLedger::resetLogPageState()
{
    mLogPageMeta = {};
    mCorruptLogPages = {};
    mActiveLogPage = {};
    mReadCachePage = {};
    mReadCachePageIdx = static_cast<uint8_t>(LOG_PAGE_COUNT);
    mActiveLogPageIdx = 0U;
    mActiveLogPageCount = 0U;
    mPhysicalLogCount = 0U;
    mNextSequence = 1U;
    mNextPageOrder = 1U;
    mPersistedSeqFloor = 0U;
    mSeqFloorCorrupt = false;
    mLogReadFailed = false;
    mLogLoadIncomplete = false;
    mLogPagesCorrupt = false;
    mLogUnsaved = false;
}

void DeliveryLedger::loadLogSequenceFloor()
{
    LogSeqFloorBlob loaded{};
    const BlobStatus status = readVersionedFromScratch<LogSeqFloorBlob, BlobStatus>(
        mStorage, mScratch, sizeof(mScratch), StorageKey::LOG_SEQ_FLOOR, loaded);
    if (status == BlobStatus::NOT_FOUND)
    {
        return;
    }
    if (status == BlobStatus::READ_FAILED)
    {
        mLogReadFailed = true;
        mLogLoadIncomplete = true;
        return;
    }
    if (status == BlobStatus::CORRUPT || loaded.nextSequence == 0U)
    {
        LOG_ERR("Corrupted log sequence floor; failing closed until explicit reset");
        mSeqFloorCorrupt = true;
        mLogPagesCorrupt = true;
        mLogLoadIncomplete = true;
        return;
    }
    mPersistedSeqFloor = loaded.nextSequence;
}

int DeliveryLedger::persistLogSequenceFloor(uint32_t nextSequence)
{
    if (nextSequence == 0U)
    {
        return -EINVAL;
    }
    const LogSeqFloorBlob blob{nextSequence};
    const int rc = writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), StorageKey::LOG_SEQ_FLOOR, blob);
    if (rc == 0)
    {
        mPersistedSeqFloor = nextSequence;
        mSeqFloorCorrupt = false;
    }
    return rc;
}

void DeliveryLedger::loadLogPages()
{
    resetLogPageState();
    loadLogSequenceFloor();
    bool foundAny = false;
    uint32_t maxNextSeq = 1U;
    uint32_t maxPageOrder = 0U;

    for (size_t pageIdx = 0U; pageIdx < LOG_PAGE_COUNT; ++pageIdx)
    {
        const uint32_t key = logPageKey(static_cast<uint8_t>(pageIdx));
        size_t len = 0U;
        const int readRc = mStorage.read(key, mScratch, sizeof(VersionedBlob<LogPageBlob>), len);
        if (readRc == -ENOENT)
        {
            continue;
        }
        if (readRc != 0 && readRc != -EILSEQ && readRc != -ENOSPC)
        {
            LOG_WRN("Transient read error on log page %zu (rc=%d); preserving page", pageIdx, readRc);
            mLogReadFailed = true;
            mLogLoadIncomplete = true;
            continue;
        }

        const auto *pageBlob = reinterpret_cast<const VersionedBlob<LogPageBlob> *>(mScratch);
        if (readRc != 0 || len != sizeof(VersionedBlob<LogPageBlob>) || pageBlob->magic != LEDGER_MAGIC ||
            pageBlob->version != LEDGER_VERSION || pageBlob->payload.count == 0U ||
            pageBlob->payload.count > LOG_PAGE_ENTRIES || pageBlob->payload.pageIndex != pageIdx ||
            pageBlob->payload.firstSequence == 0U || pageBlob->payload.pageOrder == 0U)
        {
            LOG_ERR("Corrupted log page %zu (rc=%d len=%zu); failing closed until explicit reset", pageIdx, readRc,
                    len);
            mCorruptLogPages[pageIdx] = true;
            mLogPagesCorrupt = true;
            mLogLoadIncomplete = true;
            continue;
        }

        const LogPageBlob &page = pageBlob->payload;
        uint32_t pageNextSeq = page.firstSequence;
        for (uint16_t i = 0U; i < page.count; ++i)
        {
            const uint32_t entryEnd = page.entries[i].sequence + idsRecordCount(page.entries[i]);
            if (entryEnd > pageNextSeq)
            {
                pageNextSeq = entryEnd;
            }
        }
        mLogPageMeta[pageIdx].firstSequence = page.firstSequence;
        mLogPageMeta[pageIdx].nextSequence = pageNextSeq;
        mLogPageMeta[pageIdx].pageOrder = page.pageOrder;
        mLogPageMeta[pageIdx].count = page.count;
        mLogPageMeta[pageIdx].valid = true;
        mPhysicalLogCount += page.count;

        if (pageNextSeq > maxNextSeq)
        {
            maxNextSeq = pageNextSeq;
        }
        if (!foundAny || page.pageOrder > maxPageOrder)
        {
            foundAny = true;
            maxPageOrder = page.pageOrder;
            mActiveLogPageIdx = static_cast<uint8_t>(pageIdx);
            mActiveLogPageCount = page.count;
            mActiveLogPage = page.entries;
        }
    }

    if (foundAny)
    {
        mNextSequence = maxNextSeq;
        mNextPageOrder = maxPageOrder + 1U;
    }
    if (mPersistedSeqFloor > mNextSequence)
    {
        mNextSequence = mPersistedSeqFloor;
    }
}

int DeliveryLedger::recoverLimits(bool &limitsWereReset)
{
    const BlobStatus status = loadLimits();
    if (status == BlobStatus::OK)
    {
        mCorruptKeysMask = static_cast<uint8_t>(mCorruptKeysMask & ~CORRUPT_LIMITS);
        return 0;
    }
    if (status != BlobStatus::NOT_FOUND && status != BlobStatus::CORRUPT)
    {
        LOG_ERR("Safety limits still not readable; delivery stays blocked");
        return -EIO;
    }

    // Persist therapy stop BEFORE writing replacement limits so a power cut cannot leave limits active while running
    const int stopRc = saveTherapyStopped(true);
    mTherapyStopped = true;
    if (stopRc != 0)
    {
        LOG_ERR("Failed persisting therapy stop before replacing limits (%d); keeping lockout", stopRc);
        return stopRc;
    }

    mLimits = SafetyLimits::defaultsFor(PatientType::CHILD);
    const int rc = writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), StorageKey::LIMITS, mLimits);
    if (rc == 0)
    {
        limitsWereReset = true;
        mCorruptKeysMask = static_cast<uint8_t>(mCorruptKeysMask & ~CORRUPT_LIMITS);
    }
    return rc;
}

int DeliveryLedger::recoverBasal()
{
    const BlobStatus status = loadBasal();
    if (status == BlobStatus::OK)
    {
        mCorruptKeysMask = static_cast<uint8_t>(mCorruptKeysMask & ~CORRUPT_BASAL);
        return 0;
    }
    if (status != BlobStatus::NOT_FOUND && status != BlobStatus::CORRUPT)
    {
        LOG_ERR("Basal profile still not readable; delivery stays blocked");
        return -EIO;
    }

    BasalProfileTemplates recovered{};
    recovered.slot(BasalProfileTemplates::DEFAULT_TEMPLATE_NUMBER).segmentCount = 1U;
    recovered.slot(BasalProfileTemplates::DEFAULT_TEMPLATE_NUMBER).segments[0] = BasalSegment{0U, 0.0f};
    const int rc = commitBasalTemplates(recovered, 0U, false, nullptr);
    if (rc == 0)
    {
        mCorruptKeysMask = static_cast<uint8_t>(mCorruptKeysMask & ~CORRUPT_BASAL);
    }
    return rc;
}

void DeliveryLedger::clampBasalToLimitsIfNeeded()
{
    (void)clampActiveBasalTemplateToMaxRate(mLimits.maxBasalRateUph);
}

int DeliveryLedger::recoverPlunger()
{
    if ((mCorruptKeysMask & CORRUPT_PLUNGER) != 0U)
    {
        const BlobStatus status = loadPlunger();
        if (status != BlobStatus::OK)
        {
            if (status != BlobStatus::NOT_FOUND && status != BlobStatus::CORRUPT)
            {
                LOG_ERR("Plunger state still not readable; delivery stays blocked");
                return -EIO;
            }
            mPlungerState = PlungerState{};
        }
    }

    // Always require re-priming after a storage fault reset
    mPlungerState.primed = false;
    const int rc = writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), StorageKey::PLUNGER, mPlungerState);
    if (rc == 0)
    {
        mCorruptKeysMask = static_cast<uint8_t>(mCorruptKeysMask & ~CORRUPT_PLUNGER);
    }
    return rc;
}

int DeliveryLedger::recoverInFlight()
{
    const BlobStatus status = loadInFlight();
    if (status == BlobStatus::OK)
    {
        keepNextDeliveryIdAfterInFlight();
        mCorruptKeysMask = static_cast<uint8_t>(mCorruptKeysMask & ~CORRUPT_INFLIGHT);
        return 0;
    }
    if (status != BlobStatus::NOT_FOUND && status != BlobStatus::CORRUPT)
    {
        LOG_ERR("Interrupted delivery still not readable; delivery stays blocked");
        return -EIO;
    }

    mInFlight = InFlightDelivery{};
    const int rc = persistInFlight();
    if (rc == 0)
    {
        mCorruptKeysMask = static_cast<uint8_t>(mCorruptKeysMask & ~CORRUPT_INFLIGHT);
    }
    return rc;
}

int DeliveryLedger::recoverHistory(time_t now)
{
    mCorruptKeysMask = static_cast<uint8_t>(mCorruptKeysMask & ~CORRUPT_HISTORY);
    // A read error can be temporary: never throw away recent insulin that is still in flash
    const BlobStatus status = loadHistory();
    if (status == BlobStatus::OK)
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
    if (status != BlobStatus::NOT_FOUND && status != BlobStatus::CORRUPT)
    {
        LOG_ERR("History still not readable; delivery stays blocked");
        mCorruptKeysMask |= CORRUPT_HISTORY;
        return -EIO;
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

int DeliveryLedger::recoverLogPages()
{
    loadLogPages();
    if (mLogReadFailed)
    {
        LOG_ERR("Transient read error on log page or sequence floor; aborting recovery before deleting pages");
        mCorruptKeysMask |= CORRUPT_LOG_PAGES;
        return -EIO;
    }
    if (!mLogPagesCorrupt && !mSeqFloorCorrupt)
    {
        if (mLogLoadIncomplete)
        {
            return -EIO;
        }
        mCorruptKeysMask = static_cast<uint8_t>(mCorruptKeysMask & ~CORRUPT_LOG_PAGES);
        return 0;
    }

    size_t corruptedCount = 0U;
    for (size_t pageIdx = 0U; pageIdx < LOG_PAGE_COUNT; ++pageIdx)
    {
        if (mCorruptLogPages[pageIdx])
        {
            ++corruptedCount;
        }
    }

    // Advance durable sequence floor BEFORE deleting any damaged page so a power cut cannot reuse sequence numbers
    const size_t bumpPages = (corruptedCount > 0U) ? corruptedCount : (mSeqFloorCorrupt ? 1U : 0U);
    const uint32_t baseSeq = std::max(mNextSequence, mPersistedSeqFloor);
    const uint32_t floorSeq = baseSeq + static_cast<uint32_t>(bumpPages * LOG_PAGE_ENTRIES * MAX_IDS_RECORDS_PER_ENTRY);
    const int floorRc = persistLogSequenceFloor(floorSeq);
    if (floorRc != 0)
    {
        mCorruptKeysMask |= CORRUPT_LOG_PAGES;
        return floorRc;
    }

    int firstErr = 0;
    for (size_t pageIdx = 0U; pageIdx < LOG_PAGE_COUNT; ++pageIdx)
    {
        if (!mCorruptLogPages[pageIdx])
        {
            continue;
        }
        const int rc = mStorage.remove(logPageKey(static_cast<uint8_t>(pageIdx)));
        if (rc != 0 && rc != -ENOENT && firstErr == 0)
        {
            firstErr = rc;
        }
    }

    loadLogPages();
    if (firstErr != 0 || mLogPagesCorrupt || mLogLoadIncomplete)
    {
        mCorruptKeysMask |= CORRUPT_LOG_PAGES;
        return (firstErr != 0) ? firstErr : -EIO;
    }

    mNextSequence = std::max(mNextSequence, floorSeq);
    mCorruptKeysMask = static_cast<uint8_t>(mCorruptKeysMask & ~CORRUPT_LOG_PAGES);
    return 0;
}

int DeliveryLedger::recoverFaults()
{
    const BlobStatus status = loadFaults();
    if (status != BlobStatus::OK && status != BlobStatus::NOT_FOUND && status != BlobStatus::CORRUPT)
    {
        LOG_ERR("Latched faults still not readable; delivery stays blocked");
        return -EIO;
    }

    const FaultLockoutBlob merged{mLatchedFaultMask};
    const int rc = writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), StorageKey::FAULTS, merged);
    if (rc == 0)
    {
        mCorruptKeysMask = static_cast<uint8_t>(mCorruptKeysMask & ~CORRUPT_FAULTS);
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
        // Reload persisted state first so healthy keys (limits, profile, history, faults) are preserved
        (void)loadAllState();
    }

    int firstErr = 0;
    bool limitsWereReset = false;

    const bool limitsWereCorrupt = (mCorruptKeysMask & CORRUPT_LIMITS) != 0U;
    if (limitsWereCorrupt)
    {
        firstErr = recoverLimits(limitsWereReset);
    }

    if ((mCorruptKeysMask & CORRUPT_BASAL) != 0U)
    {
        const int rc = recoverBasal();
        if (firstErr == 0)
        {
            firstErr = rc;
        }
    }

    if (limitsWereCorrupt && (mCorruptKeysMask & CORRUPT_LIMITS) == 0U && (mCorruptKeysMask & CORRUPT_BASAL) == 0U)
    {
        clampBasalToLimitsIfNeeded();
    }

    {
        const int rc = recoverPlunger();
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

    if ((mCorruptKeysMask & CORRUPT_LOG_PAGES) != 0U || mLogPagesCorrupt)
    {
        const int rc = recoverLogPages();
        if (firstErr == 0)
        {
            firstErr = rc;
        }
    }

    if ((mCorruptKeysMask & CORRUPT_FAULTS) != 0U)
    {
        const int rc = recoverFaults();
        if (firstErr == 0)
        {
            firstErr = rc;
        }
    }

    // Preserve healthy event log; append an internal audit record for the fault reset
    const int logRc = appendLog(LedgerEventType::FAULT, 0.0f, static_cast<uint16_t>(AnnunciationType::SYSTEM_ISSUE),
                                (now > 0) ? now : 0, history_detail::pack(0U, AnnunciationEventState::AUDIT));
    if (firstErr == 0)
    {
        firstErr = logRc;
    }

    if (firstErr == 0 && mCorruptKeysMask == 0U)
    {
        mBasalProfileClampedOnInit = false;
    }
    return (firstErr != 0) ? firstErr : ((mCorruptKeysMask != 0U) ? -EIO : 0);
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
    else
    {
        const bool moved = moveHistory(deltaSec, nowSec);
        const bool newlyChanged = !mDayDateTimeChanged;
        mDayDateTimeChanged = true;
        if (moved || newlyChanged)
        {
            rc = persistHistory();
        }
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

int DeliveryLedger::markDateTimeChanged()
{
    if (mDayDateTimeChanged && !mDayDateTimeChangedUnsaved)
    {
        return 0;
    }
    mDayDateTimeChanged = true;
    mDayDateTimeChangedUnsaved = true;
    return isDeliveredTotalValid() ? persistHistory() : 0;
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

int DeliveryLedger::beginDelivery(DeliveryKind kind, float requestedUnits, float startReservoirUnits, time_t timestamp,
                                  BolusActivationType activationType)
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
    mInFlight.activationType = activationType;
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

int DeliveryLedger::commitDelivery(float finalDeliveredUnits, float finalReservoirUnits, bool aborted, time_t timestamp,
                                   bool byFault)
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
    if (kind == DeliveryKind::BOLUS) // Basal is only in the totals
    {
        const LedgerEventType logType = aborted ? LedgerEventType::BOLUS_ABORTED : LedgerEventType::BOLUS_DELIVERED;
        const uint16_t bolusIdCode = bolusId(committedDeliveryId);
        const auto activationType = static_cast<uint16_t>(mInFlight.activationType);
        logRc = appendLog(logType, confirmedUnits, bolusIdCode, timestamp,
                          history_detail::pack(activationType, byFault ? 1U : 0U));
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

    const uint16_t reconciledBolus = (kind == DeliveryKind::BOLUS) ? bolusId(mInFlight.deliveryId) : 0U;
    (void)appendLog(LedgerEventType::BROWNOUT_RECONCILED, reconciledUnits, result.discrepancyDetected ? 1U : 0U,
                    effectiveTs,
                    history_detail::pack(static_cast<uint16_t>(mInFlight.activationType), reconciledBolus));
    return result;
}

ReconciliationResult DeliveryLedger::reconcileConservativelyWithoutMeasurement(time_t now)
{
    ReconciliationResult result{};
    if (!mInFlight.active)
    {
        return result;
    }

    result.hadInFlight = true;
    result.requestedUnits = mInFlight.requestedUnits;

    const float reconciledUnits = std::max(mInFlight.requestedUnits, mInFlight.reportedDeliveredUnits);
    const DeliveryKind kind = mInFlight.kind;
    const time_t effectiveTs =
        (now >= static_cast<time_t>(mInFlight.timestamp)) ? now : static_cast<time_t>(mInFlight.timestamp);

    if (mInFlight.deliveryId != 0U && mInFlight.deliveryId == mLastCommittedDeliveryId)
    {
        if (mPersistedCommittedDeliveryId == mLastCommittedDeliveryId)
        {
            // Already persisted to flash before a power cut cleared inflt: do not double-count or duplicate log
            result.alreadyCommitted = true;
            result.reconciledUnits = 0.0f;
            mInFlight.active = false;
            (void)persistInFlight();
            return result;
        }
        // Retrying an unsaved RAM commit from a previous failed persistHistory()
        if (persistHistory() != 0)
        {
            LOG_ERR("Failed persisting previously recorded history during conservative reconciliation");
            return result;
        }
        mPersistedCommittedDeliveryId = mLastCommittedDeliveryId;
        result.reconciledUnits = reconciledUnits;
        result.discrepancyDetected = true;
        mInFlight.active = false;
        (void)persistInFlight();
        const uint16_t reconciledBolus = (kind == DeliveryKind::BOLUS) ? bolusId(mInFlight.deliveryId) : 0U;
        (void)appendLog(LedgerEventType::BROWNOUT_RECONCILED, reconciledUnits, 1U, effectiveTs,
                        history_detail::pack(static_cast<uint16_t>(mInFlight.activationType), reconciledBolus));
        return result;
    }

    result.reconciledUnits = reconciledUnits;
    result.discrepancyDetected = true;

    (void)checkDailyRollover(effectiveTs);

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
        const uint16_t reconciledBolus = (kind == DeliveryKind::BOLUS) ? bolusId(mInFlight.deliveryId) : 0U;
        (void)appendLog(LedgerEventType::BROWNOUT_RECONCILED, reconciledUnits, 1U, effectiveTs,
                        history_detail::pack(static_cast<uint16_t>(mInFlight.activationType), reconciledBolus));
    }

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

    const int rc = writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), StorageKey::LIMITS, limits);
    if (rc != 0)
    {
        return rc;
    }
    mLimits = limits;
    return 0;
}

int DeliveryLedger::persistBasalRecord(const BasalProfileTemplates &templates, uint8_t historyMask,
                                       uint32_t firstSequence)
{
    auto *blob = reinterpret_cast<VersionedBlob<BasalRecord> *>(mScratch);
    blob->magic = LEDGER_MAGIC;
    blob->version = LEDGER_VERSION;
    blob->reserved = 0U;
    blob->payload.templates = templates;
    blob->payload.historyMask = historyMask;
    blob->payload.historySequence = firstSequence;
    return mStorage.write(StorageKey::BASAL, blob, sizeof(*blob));
}

int DeliveryLedger::commitBasalTemplates(const BasalProfileTemplates &updated, uint8_t modifiedMask,
                                         bool retainClampOnFailure, BasalTemplateCommit *outCommit)
{
    BasalTemplateCommit result{};
    result.revision = mBasalTemplateRevision;
    if (!BasalProfileTemplates::isValidTemplateNumber(updated.activeTemplate) ||
        updated.activeProfile().segmentCount == 0U || !updated.activeProfile().isValid(mLimits.maxBasalRateUph))
    {
        LOG_ERR("Rejecting invalid active basal template");
        if (outCommit != nullptr)
        {
            *outCommit = result;
        }
        return -EINVAL;
    }
    for (const BasalProfile &profile : updated.profiles)
    {
        if (profile.segmentCount > 0U && !profile.isValid(SafetyLimits::HARD_MAX_BASAL_RATE_UPH))
        {
            LOG_ERR("Rejecting invalid basal template set");
            if (outCommit != nullptr)
            {
                *outCommit = result;
            }
            return -EINVAL;
        }
    }

    const uint8_t configured = updated.configuredMask();
    const uint8_t changed = static_cast<uint8_t>((modifiedMask | mBasalClampUnsavedMask) & configured);
    const uint8_t pending = static_cast<uint8_t>((mBasalHistoryMask | changed) & configured);
    // The first set bit identifies the group whose sequence was reserved.
    const uint8_t reservedBit = static_cast<uint8_t>(mBasalHistoryMask & -mBasalHistoryMask);
    const uint8_t firstBit = static_cast<uint8_t>(pending & -pending);
    uint32_t firstSequence = 0U;
    if (reservedBit == firstBit && (changed & reservedBit) == 0U && mBasalHistorySequence != 0U)
    {
        firstSequence = mBasalHistorySequence;
    }
    else if (pending != 0U && !mLogLoadIncomplete && !mLogPagesCorrupt)
    {
        firstSequence = mNextSequence;
    }
    const int rc = persistBasalRecord(updated, pending, firstSequence);
    if (rc != 0)
    {
        const uint8_t activeMask = BasalProfileTemplates::maskFor(mBasalTemplates.activeTemplate);
        if (retainClampOnFailure && updated.activeTemplate == mBasalTemplates.activeTemplate &&
            (modifiedMask & static_cast<uint8_t>(~activeMask)) == 0U)
        {
            mBasalTemplates = updated;
            mBasalClampUnsavedMask =
                static_cast<uint8_t>((mBasalClampUnsavedMask | modifiedMask) & configured & activeMask);
            ++mBasalTemplateRevision;
            result.revision = mBasalTemplateRevision;
        }
        if (outCommit != nullptr)
        {
            *outCommit = result;
        }
        return rc;
    }

    result.changedProfilesMask = changed;
    result.activeChanged = updated.activeTemplate != mBasalTemplates.activeTemplate;
    mBasalTemplates = updated;
    mBasalHistoryMask = pending;
    mBasalHistorySequence = firstSequence;
    mBasalClampUnsavedMask = 0U;
    ++mBasalTemplateRevision;
    result.revision = mBasalTemplateRevision;
    if (outCommit != nullptr)
    {
        *outCommit = result;
    }
    return 0;
}

int DeliveryLedger::saveBasalProfile(const BasalProfile &profile, BasalTemplateCommit *outCommit)
{
    return saveBasalTemplate(mBasalTemplates.activeTemplate, profile, outCommit);
}

int DeliveryLedger::saveBasalTemplate(uint8_t templateNumber, const BasalProfile &profile,
                                      BasalTemplateCommit *outCommit)
{
    if (!BasalProfileTemplates::isValidTemplateNumber(templateNumber) || !profile.isValid(mLimits.maxBasalRateUph))
    {
        LOG_ERR("Rejecting invalid basal template edit");
        return -EINVAL;
    }

    BasalProfileTemplates updated = mBasalTemplates;
    updated.slot(templateNumber) = profile;
    return commitBasalTemplates(updated, BasalProfileTemplates::maskFor(templateNumber), false, outCommit);
}

int DeliveryLedger::activateBasalTemplate(uint8_t templateNumber, BasalTemplateCommit *outCommit)
{
    if (!BasalProfileTemplates::isValidTemplateNumber(templateNumber) ||
        mBasalTemplates.slot(templateNumber).segmentCount == 0U)
    {
        return -EINVAL;
    }

    BasalProfileTemplates updated = mBasalTemplates;
    BasalProfile &target = updated.slot(templateNumber);
    const bool clamped = clampBasalProfile(target, mLimits.maxBasalRateUph);
    updated.activeTemplate = templateNumber;
    if (!clamped && updated.activeTemplate == mBasalTemplates.activeTemplate && !hasUnsavedBasalClamp())
    {
        if (outCommit != nullptr)
        {
            *outCommit = BasalTemplateCommit{0U, false, mBasalTemplateRevision};
        }
        return 0;
    }
    const uint8_t modifiedMask = clamped ? BasalProfileTemplates::maskFor(templateNumber) : 0U;
    return commitBasalTemplates(updated, modifiedMask, false, outCommit);
}

int DeliveryLedger::resetBasalTemplates(uint8_t templateMask, BasalTemplateCommit *outCommit)
{
    const uint8_t activeMask = BasalProfileTemplates::maskFor(mBasalTemplates.activeTemplate);
    if (templateMask == 0U || (templateMask & static_cast<uint8_t>(~BasalProfileTemplates::VALID_MASK)) != 0U ||
        (templateMask & activeMask) != 0U)
    {
        return -EINVAL;
    }
    for (uint8_t i = 0U; i < BasalProfileTemplates::COUNT; ++i)
    {
        const uint8_t slotMask = static_cast<uint8_t>(1U << i);
        if ((templateMask & slotMask) != 0U && mBasalTemplates.profiles[i].segmentCount == 0U)
        {
            return -EINVAL;
        }
    }

    BasalProfileTemplates updated = mBasalTemplates;
    for (uint8_t i = 0U; i < BasalProfileTemplates::COUNT; ++i)
    {
        if ((templateMask & static_cast<uint8_t>(1U << i)) != 0U)
        {
            updated.profiles[i] = BasalProfile{};
        }
    }
    return commitBasalTemplates(updated, templateMask, false, outCommit);
}

int DeliveryLedger::clampActiveBasalTemplateToMaxRate(float maxBasalRateUph, BasalTemplateCommit *outCommit)
{
    if (!std::isfinite(maxBasalRateUph) || maxBasalRateUph <= 0.0f ||
        maxBasalRateUph > SafetyLimits::HARD_MAX_BASAL_RATE_UPH)
    {
        return -EINVAL;
    }

    BasalProfileTemplates updated = mBasalTemplates;
    const bool clamped = clampBasalProfile(updated.slot(updated.activeTemplate), maxBasalRateUph);
    if (!clamped && !hasUnsavedBasalClamp())
    {
        if (outCommit != nullptr)
        {
            *outCommit = BasalTemplateCommit{0U, false, mBasalTemplateRevision};
        }
        return 0;
    }
    const uint8_t activeMask = BasalProfileTemplates::maskFor(updated.activeTemplate);
    return commitBasalTemplates(updated, clamped ? activeMask : 0U, true, outCommit);
}

int DeliveryLedger::flushBasalTemplateChanges(BasalTemplateCommit *outCommit)
{
    if (!hasUnsavedBasalClamp())
    {
        if (outCommit != nullptr)
        {
            *outCommit = BasalTemplateCommit{0U, false, mBasalTemplateRevision};
        }
        return 0;
    }
    return commitBasalTemplates(mBasalTemplates, 0U, false, outCommit);
}

int DeliveryLedger::flushBasalTemplateHistory(time_t now)
{
    if (mBasalHistoryMask == 0U)
    {
        return 0;
    }
    if (now <= 0 || hasUnsavedBasalClamp())
    {
        return -EAGAIN;
    }
    if (!ensureLogComplete() || mLogPagesCorrupt)
    {
        return -EIO;
    }
    for (uint8_t number = 1U; number <= BasalProfileTemplates::COUNT; ++number)
    {
        if ((mBasalHistoryMask & BasalProfileTemplates::maskFor(number)) != 0U)
        {
            const int rc = flushBasalProfileGroup(number, now);
            if (rc != 0)
            {
                return rc;
            }
        }
    }
    return 0;
}

int DeliveryLedger::persistBasalHistoryProgress(uint8_t historyMask, uint32_t firstSequence)
{
    const int rc = persistBasalRecord(mBasalTemplates, historyMask, firstSequence);
    if (rc == 0)
    {
        mBasalHistoryMask = historyMask;
        mBasalHistorySequence = firstSequence;
    }
    return rc;
}

int DeliveryLedger::flushBasalProfileGroup(uint8_t templateNumber, time_t now)
{
    // The planned sequence persists before the atomic page write. If only acknowledgement failed,
    // the first block at that sequence proves that the complete group is already durable.
    bool alreadyLogged = false;
    if (mBasalHistorySequence != 0U && mBasalHistorySequence < mNextSequence)
    {
        LedgerLogEntry first{};
        size_t count = 0U;
        if (!readLogPageBySequence(mBasalHistorySequence, &first, 1U, count))
        {
            return -EIO;
        }
        alreadyLogged = count == 1U && first.sequence == mBasalHistorySequence &&
                        first.type == LedgerEventType::BASAL_PROFILE_BLOCK_CHANGED &&
                        first.detail == history_detail::pack(1U, templateNumber);
    }
    if (!alreadyLogged)
    {
        if (mBasalHistorySequence != mNextSequence)
        {
            const int rc = persistBasalHistoryProgress(mBasalHistoryMask, mNextSequence);
            if (rc != 0)
            {
                return rc;
            }
        }
        const int rc = appendBasalProfileGroup(templateNumber, now);
        if (rc != 0)
        {
            return rc;
        }
    }
    const uint8_t remaining = static_cast<uint8_t>(mBasalHistoryMask & ~BasalProfileTemplates::maskFor(templateNumber));
    return persistBasalHistoryProgress(remaining, 0U);
}

int DeliveryLedger::savePlungerState(const PlungerState &state)
{
    if (!std::isfinite(state.reservoirUnits) || state.reservoirUnits < 0.0f)
    {
        LOG_ERR("Rejecting invalid PlungerState");
        return -EINVAL;
    }

    const int rc = writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), StorageKey::PLUNGER, state);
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

    if (mStorageInitFailed || (mCorruptKeysMask & CORRUPT_FAULTS) != 0U)
    {
        // Keep new lockouts in RAM without overwriting unread lockouts in flash
        mLatchedFaultMask = static_cast<uint8_t>(mLatchedFaultMask | faultMask);
        return -EIO;
    }

    const FaultLockoutBlob blob{faultMask};
    const int rc = writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), StorageKey::FAULTS, blob);
    if (rc != 0)
    {
        return rc;
    }
    mLatchedFaultMask = faultMask;
    return 0;
}

int DeliveryLedger::appendLog(LedgerEventType type, float units, uint16_t code, time_t timestamp, uint32_t detail)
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
    const int rc = prepareLogPage(1U);
    if (rc != 0)
    {
        return rc;
    }
    stageLogEntry(LedgerLogEntry{0U, detail, timestamp, units, code, type});
    return persistActiveLogPage();
}

int DeliveryLedger::appendBasalProfileGroup(uint8_t templateNumber, time_t now)
{
    const BasalProfile &profile = mBasalTemplates.slot(templateNumber);
    const int rc = prepareLogPage(profile.segmentCount);
    if (rc != 0)
    {
        return rc;
    }
    for (uint8_t i = 0U; i < profile.segmentCount; ++i)
    {
        const uint16_t end =
            (i + 1U < profile.segmentCount) ? profile.segments[i + 1U].startMinuteOfDay : BasalProfile::MINUTES_PER_DAY;
        const uint16_t minutes = end - profile.segments[i].startMinuteOfDay;
        stageLogEntry(LedgerLogEntry{0U, history_detail::pack(i + 1U, templateNumber), now, profile.segments[i].rateUph,
                                     minutes, LedgerEventType::BASAL_PROFILE_BLOCK_CHANGED});
    }
    return persistActiveLogPage();
}

int DeliveryLedger::prepareLogPage(size_t entryCount)
{
    if (entryCount == 0U || entryCount > LOG_PAGE_ENTRIES)
    {
        LOG_ERR("Invalid number of log entries: %zu", entryCount);
        return -EINVAL;
    }
    if (mLogLoadIncomplete)
    {
        loadLogPages();
        if (mLogPagesCorrupt)
        {
            mCorruptKeysMask |= CORRUPT_LOG_PAGES;
        }
        if (mLogLoadIncomplete)
        {
            LOG_ERR("Refusing log append while unreadable log page makes newest sequence uncertain");
            return -EIO;
        }
    }

    const bool pageGap = (mActiveLogPageCount > 0U) && (mNextSequence != mLogPageMeta[mActiveLogPageIdx].nextSequence);
    if (mActiveLogPageCount + entryCount > LOG_PAGE_ENTRIES || pageGap)
    {
        if (mLogUnsaved && persistActiveLogPage() != 0)
        {
            LOG_ERR("Refusing log append while the full log page is not saved");
            return -EIO;
        }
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
    return 0;
}

void DeliveryLedger::stageLogEntry(LedgerLogEntry entry)
{
    entry.sequence = mNextSequence;

    if (mActiveLogPageCount == 0U)
    {
        mLogPageMeta[mActiveLogPageIdx].firstSequence = entry.sequence;
        mLogPageMeta[mActiveLogPageIdx].nextSequence = entry.sequence;
        mLogPageMeta[mActiveLogPageIdx].pageOrder = mNextPageOrder;
        ++mNextPageOrder;
        mLogPageMeta[mActiveLogPageIdx].valid = true;
    }

    mActiveLogPage[mActiveLogPageCount] = entry;
    ++mActiveLogPageCount;
    mLogPageMeta[mActiveLogPageIdx].count = mActiveLogPageCount;
    ++mPhysicalLogCount;
    mNextSequence += idsRecordCount(entry);
    mLogPageMeta[mActiveLogPageIdx].nextSequence = mNextSequence;
}

bool DeliveryLedger::ensureLogComplete()
{
    if (mLogLoadIncomplete)
    {
        loadLogPages();
        if (mLogPagesCorrupt)
        {
            mCorruptKeysMask |= CORRUPT_LOG_PAGES;
        }
    }
    return !mLogLoadIncomplete && (!mLogUnsaved || persistActiveLogPage() == 0);
}

std::optional<LedgerLogEntry> DeliveryLedger::latestUnclosedTbr() const
{
    if (mLogLoadIncomplete || mLogPagesCorrupt)
    {
        return std::nullopt;
    }

    std::array<uint8_t, LOG_PAGE_COUNT> order{};
    size_t pageCount = 0U;
    collectOrderedLogPages(order, pageCount);

    for (size_t i = pageCount; i > 0U; --i)
    {
        const uint8_t pageIdx = order[i - 1U];
        const LedgerLogEntry *entries = nullptr;
        uint16_t count = 0U;
        if (pageIdx == mActiveLogPageIdx)
        {
            entries = mActiveLogPage.data();
            count = mActiveLogPageCount;
        }
        else
        {
            if (!loadPageIntoReadCache(pageIdx))
            {
                return std::nullopt;
            }
            entries = mReadCachePage.data();
            count = mLogPageMeta[pageIdx].count;
        }

        for (uint16_t j = count; j > 0U; --j)
        {
            const LedgerLogEntry &entry = entries[j - 1U];
            if (entry.type == LedgerEventType::TBR_ENDED)
            {
                return std::nullopt;
            }
            if (entry.type == LedgerEventType::TBR_STARTED || entry.type == LedgerEventType::TBR_CHANGED)
            {
                return entry;
            }
        }
    }
    return std::nullopt;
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

    const uint32_t key = logPageKey(pageIdx);
    size_t pageLen = 0U;
    auto *pageBlob = reinterpret_cast<VersionedBlob<LogPageBlob> *>(mScratch);
    const int rc = mStorage.read(key, pageBlob, sizeof(VersionedBlob<LogPageBlob>), pageLen);
    if (rc != 0 || pageLen != sizeof(VersionedBlob<LogPageBlob>) || pageBlob->magic != LEDGER_MAGIC ||
        pageBlob->version != LEDGER_VERSION || pageBlob->payload.pageIndex != pageIdx)
    {
        LOG_ERR("Failed reading log page %u (rc=%d)", static_cast<unsigned>(pageIdx), rc);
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
        while (insertPos > 0U && mLogPageMeta[outOrder[insertPos - 1U]].pageOrder > mLogPageMeta[p].pageOrder)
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
    bool skippingLeadingOrphans = true;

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
        if (!skippingLeadingOrphans && meta.nextSequence <= minSequence)
        {
            continue;
        }

        for (size_t off = startOffset; off < meta.count && outCount < maxEntries; ++off)
        {
            LedgerLogEntry entry{};
            if (!readLogEntryFromPage(pageIdx, off, entry))
            {
                return false;
            }
            const uint32_t recordCount = idsRecordCount(entry);
            if (recordCount == 0U)
            {
                continue;
            }
            const bool isContinuationBlock =
                entry.type == LedgerEventType::BASAL_PROFILE_BLOCK_CHANGED && history_detail::low(entry.detail) > 1U;
            if (skippingLeadingOrphans)
            {
                if (isContinuationBlock)
                {
                    continue;
                }
                skippingLeadingOrphans = false;
            }
            if (entry.sequence + recordCount <= minSequence)
            {
                continue;
            }
            if (expectedNextSeq != 0U && entry.sequence != expectedNextSeq && outGapDetected != nullptr)
            {
                *outGapDetected = true;
            }
            expectedNextSeq = entry.sequence + recordCount;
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
        const uint32_t basalMilli = history_detail::toMilli(mDailyBasalUnits, DailyTotalDetail::BASAL_MASK);
        const uint32_t detail =
            mDayDateTimeChanged ? (basalMilli | DailyTotalDetail::DATE_TIME_CHANGED_FLAG) : basalMilli;
        rc = appendLog(LedgerEventType::DAILY_TOTAL, mDailyBolusUnits, static_cast<uint16_t>(mCurrentLocalDay),
                       endOfDayTs, detail);
        if (rc == 0)
        {
            mDayDateTimeChanged = false;
        }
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
    const int rc = writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), StorageKey::TIME_ZONE, blob);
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
    const int rc = writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), StorageKey::THERAPY_STOPPED,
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
    const BlobStatus status = readVersionedFromScratch<TherapyStateBlob, BlobStatus>(
        mStorage, mScratch, sizeof(mScratch), StorageKey::THERAPY_STOPPED, blob);
    // Stopped if it cannot be read or is damaged: only the user may start the insulin again
    const bool isRunning = (status == BlobStatus::NOT_FOUND) || // Never stopped
                           (status == BlobStatus::OK && blob.code == THERAPY_RUNNING_CODE);
    mTherapyStopped = !isRunning;
    mTherapyStopSaved = status == BlobStatus::OK && blob.code == THERAPY_STOPPED_CODE;
}

void DeliveryLedger::loadTimeZone()
{
    TimeZoneBlob blob{};
    const BlobStatus status = readVersionedFromScratch<TimeZoneBlob, BlobStatus>(mStorage, mScratch, sizeof(mScratch),
                                                                                 StorageKey::TIME_ZONE, blob);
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
    blob->reserved = static_cast<uint16_t>((mDayIncomplete ? HISTORY_DAY_INCOMPLETE : 0U) |
                                           (mDayDateTimeChanged ? HISTORY_DAY_DATE_TIME_CHANGED : 0U));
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
    const int rc = mStorage.write(StorageKey::HISTORY, blob, sizeof(VersionedBlob<HistoryBlob>));
    if (rc == 0)
    {
        mDayDateTimeChangedUnsaved = false;
    }
    return rc;
}

int DeliveryLedger::persistActiveLogPage()
{
    if (mActiveLogPageIdx >= LOG_PAGE_COUNT || mActiveLogPageCount == 0U || mActiveLogPageCount > LOG_PAGE_ENTRIES)
    {
        return -EINVAL;
    }

    auto *blob = reinterpret_cast<VersionedBlob<LogPageBlob> *>(mScratch);
    blob->magic = LEDGER_MAGIC;
    blob->version = LEDGER_VERSION;
    blob->reserved = 0U;
    blob->payload.firstSequence = mLogPageMeta[mActiveLogPageIdx].firstSequence;
    blob->payload.pageOrder = mLogPageMeta[mActiveLogPageIdx].pageOrder;
    blob->payload.count = mActiveLogPageCount;
    blob->payload.pageIndex = mActiveLogPageIdx;
    blob->payload.entries = mActiveLogPage;
    const int rc = mStorage.write(logPageKey(mActiveLogPageIdx), blob, sizeof(VersionedBlob<LogPageBlob>));
    mLogUnsaved = rc != 0;
    return rc;
}

int DeliveryLedger::persistInFlight()
{
    return writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), StorageKey::INFLIGHT, mInFlight);
}
