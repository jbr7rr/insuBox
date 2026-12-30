#include <pump/DeliveryLedger.h>
#include <utils/TimeZonePlaces.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <limits>

#define LOG_LEVEL LOG_LEVEL_WRN
#include <zephyr/logging/log.h>
#include <zephyr/sys/crc.h>

LOG_MODULE_REGISTER(ib_delivery_ledger);

namespace
{
    constexpr uint32_t LEDGER_MAGIC = 0x49424C32U; // "IBL2"
    constexpr uint16_t LEDGER_VERSION = 3U;        // Bump whenever any persisted struct layout changes
    constexpr float HALL_DISCREPANCY_TOLERANCE_U = 0.05f;

    constexpr char KEY_LIMITS[] = "limits";
    constexpr char KEY_BASAL[] = "basal";
    constexpr char KEY_PLUNGER[] = "plunger";
    constexpr char KEY_INFLIGHT[] = "inflt";
    constexpr char KEY_HISTORY[] = "hist";
    constexpr char KEY_HISTORY_SHIFT[] = "shift";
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

    template <typename T> struct VersionedBlob
    {
        uint32_t magic;
        uint16_t version;
        uint16_t reserved;
        uint32_t payloadBytes;
        uint32_t crc; // Of everything before and after this field
        T payload;
    };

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
        int64_t appliedShiftSec; // Part of MissedShiftBlob::totalSec that these timestamps already contain
    };

    /// Total of all clock corrections made while the history could not be read.
    struct MissedShiftBlob
    {
        int64_t totalSec;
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

    /// Checksum of all stored bytes except the checksum itself.
    template <typename T> uint32_t blobCrc(const VersionedBlob<T> &blob)
    {
        constexpr size_t CRC_OFFSET = offsetof(VersionedBlob<T>, crc);
        constexpr size_t AFTER_CRC = CRC_OFFSET + sizeof(blob.crc);
        const auto *bytes = reinterpret_cast<const uint8_t *>(&blob);
        return crc32_ieee_update(crc32_ieee(bytes, CRC_OFFSET), bytes + AFTER_CRC, sizeof(blob) - AFTER_CRC);
    }

    /// Complete the header of a blob whose payload is filled in, and store it.
    template <typename T>
    int sealAndWrite(IStorage &storage, const char *key, VersionedBlob<T> &blob, uint16_t reserved = 0U)
    {
        blob.magic = LEDGER_MAGIC;
        blob.version = LEDGER_VERSION;
        blob.reserved = reserved;
        blob.payloadBytes = sizeof(T);
        blob.crc = blobCrc(blob);
        return storage.write(key, &blob, sizeof(blob));
    }

    template <typename T>
    int writeVersionedToScratch(IStorage &storage, uint8_t *scratch, size_t scratchSize, const char *key,
                                const T &payload)
    {
        if (key == nullptr || key[0] == '\0' || scratch == nullptr || sizeof(VersionedBlob<T>) > scratchSize)
        {
            return -EINVAL;
        }
        auto *blob = reinterpret_cast<VersionedBlob<T> *>(scratch);
        blob->payload = payload;
        return sealAndWrite(storage, key, *blob);
    }

    /**
     * @brief Check a blob that was read from storage.
     *
     * @return 0 if it can be used, `-ENOENT` if there is none, `-EIO` if it could not be read (can be temporary: the
     * data may still be good), or `-EILSEQ` if it is damaged or from other firmware.
     */
    template <typename T> int checkBlob(const char *key, int readRc, const void *data, size_t actualLen)
    {
        if (readRc == -ENOENT)
        {
            return -ENOENT;
        }
        if (readRc != 0 && readRc != -ENOSPC)
        {
            LOG_ERR("Storage read failed for key %s (rc=%d)", key, readRc);
            return -EIO;
        }
        if (readRc != 0 || data == nullptr || actualLen != sizeof(VersionedBlob<T>))
        {
            LOG_ERR("Damaged blob for key %s (rc=%d len=%zu)", key, readRc, actualLen);
            return -EILSEQ;
        }
        const auto &blob = *static_cast<const VersionedBlob<T> *>(data);
        if (blob.magic != LEDGER_MAGIC || blob.version != LEDGER_VERSION || blob.payloadBytes != sizeof(T) ||
            blob.crc != blobCrc(blob))
        {
            LOG_ERR("Damaged or incompatible blob for key %s (version=%u)", key, static_cast<unsigned>(blob.version));
            return -EILSEQ;
        }
        return 0;
    }

    /// Like `checkBlob()`, and copies the payload if it can be used.
    template <typename T>
    int decodeVersionedBlob(const char *key, int readRc, const void *data, size_t actualLen, T &outPayload)
    {
        const int rc = checkBlob<T>(key, readRc, data, actualLen);
        if (rc == 0)
        {
            outPayload = static_cast<const VersionedBlob<T> *>(data)->payload;
        }
        return rc;
    }

    template <typename T>
    int readVersionedFromScratch(IStorage &storage, uint8_t *scratch, size_t scratchSize, const char *key,
                                 T &outPayload)
    {
        if (key == nullptr || key[0] == '\0' || scratch == nullptr || sizeof(VersionedBlob<T>) > scratchSize)
        {
            return -EINVAL;
        }
        size_t actualLen = 0U;
        const int rc = storage.read(key, scratch, sizeof(VersionedBlob<T>), actualLen);
        return decodeVersionedBlob(key, rc, scratch, actualLen, outPayload);
    }

    bool parseLogPageKey(const char *key, size_t &outPageIdx)
    {
        if (key == nullptr || key[0] != 'l' || key[1] != 'g' || key[2] < '0' || key[2] > '9' || key[3] < '0' ||
            key[3] > '9' || key[4] != '\0')
        {
            return false;
        }
        const size_t idx = static_cast<size_t>((key[2] - '0') * 10 + (key[3] - '0'));
        if (idx >= DeliveryLedger::LOG_PAGE_COUNT)
        {
            return false;
        }
        outPageIdx = idx;
        return true;
    }

    struct BootScanState
    {
        DeliveryLedger *ledger{nullptr};
        bool foundAnyKey{false};
        SafetyLimits limits{};
        int limitsRc{-ENOENT};
        BasalProfile basal{};
        int basalRc{-ENOENT};
        PlungerState plunger{};
        int plungerRc{-ENOENT};
        InFlightDelivery inFlight{};
        int inFlightRc{-ENOENT};
        TimeZoneBlob timeZone{};
        int timeZoneRc{-ENOENT};
        TherapyStateBlob therapyStopped{};
        int therapyStoppedRc{-ENOENT};
        MissedShiftBlob shift{};
        int shiftRc{-ENOENT};
        FaultLockoutBlob faults{};
        int faultsRc{-ENOENT};
        int histRc{-ENOENT};
        bool foundAnyLogPage{false};
        uint32_t maxLastLogSeq{0U};
        uint32_t corruptLogPagesMask{0U};
    };

    struct LogPageScanState
    {
        DeliveryLedger *ledger{nullptr};
        bool foundAny{false};
        uint32_t maxLastSeq{0U};
        uint32_t corruptMask{0U};
    };
} // namespace

DeliveryLedger::DeliveryLedger(IStorage &storage) : mStorage(storage)
{
    static_assert(sizeof(VersionedBlob<SafetyLimits>) <= SCRATCH_BUFFER_BYTES, "SafetyLimits exceeds scratch");
    static_assert(sizeof(VersionedBlob<BasalProfile>) <= SCRATCH_BUFFER_BYTES, "BasalProfile exceeds scratch");
    static_assert(sizeof(VersionedBlob<PlungerState>) <= SCRATCH_BUFFER_BYTES, "PlungerState exceeds scratch");
    static_assert(sizeof(VersionedBlob<InFlightDelivery>) <= SCRATCH_BUFFER_BYTES, "InFlight exceeds scratch");
    static_assert(sizeof(VersionedBlob<TimeZoneBlob>) <= SCRATCH_BUFFER_BYTES, "TimeZoneBlob exceeds scratch");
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
        markNothingLoaded();
        LOG_ERR("DeliveryLedger storage init failed: %d", rc);
        return rc;
    }

    mStorageInitFailed = false;
    return loadAllState();
}

void DeliveryLedger::markNothingLoaded()
{
    mCorruptKeysMask =
        CORRUPT_LIMITS | CORRUPT_BASAL | CORRUPT_PLUNGER | CORRUPT_INFLIGHT | CORRUPT_HISTORY | CORRUPT_FAULTS;
    mStorageInitFailed = true; // A reset must load everything again
    mLogLoadIncomplete = true;
    mTherapyStopped = true;
    mTherapyStopSaved = false;
}

int DeliveryLedger::loadAllState()
{
    mCorruptKeysMask = 0U;
    mBasalProfileClamped = false;
    resetLogPageState();

    BootScanState scan{};
    scan.ledger = this;

    const auto scanCb = [](const char *key, int readRc, const void *data, size_t len, void *ctx) {
        auto *st = static_cast<BootScanState *>(ctx);
        st->foundAnyKey = true;
        size_t pageIdx = 0U;
        if (parseLogPageKey(key, pageIdx))
        {
            st->ledger->handleScannedLogPage(pageIdx, readRc, data, len, st->foundAnyLogPage, st->maxLastLogSeq,
                                             st->corruptLogPagesMask);
        }
        else if (std::strcmp(key, KEY_LIMITS) == 0)
        {
            st->limitsRc = decodeVersionedBlob(key, readRc, data, len, st->limits);
        }
        else if (std::strcmp(key, KEY_BASAL) == 0)
        {
            st->basalRc = decodeVersionedBlob(key, readRc, data, len, st->basal);
        }
        else if (std::strcmp(key, KEY_PLUNGER) == 0)
        {
            st->plungerRc = decodeVersionedBlob(key, readRc, data, len, st->plunger);
        }
        else if (std::strcmp(key, KEY_INFLIGHT) == 0)
        {
            st->inFlightRc = decodeVersionedBlob(key, readRc, data, len, st->inFlight);
        }
        else if (std::strcmp(key, KEY_TIME_ZONE) == 0)
        {
            st->timeZoneRc = decodeVersionedBlob(key, readRc, data, len, st->timeZone);
        }
        else if (std::strcmp(key, KEY_THERAPY_STOPPED) == 0)
        {
            st->therapyStoppedRc = decodeVersionedBlob(key, readRc, data, len, st->therapyStopped);
        }
        else if (std::strcmp(key, KEY_HISTORY_SHIFT) == 0)
        {
            st->shiftRc = decodeVersionedBlob(key, readRc, data, len, st->shift);
        }
        else if (std::strcmp(key, KEY_HISTORY) == 0)
        {
            st->histRc = st->ledger->parseHistoryBlob(readRc, data, len);
        }
        else if (std::strcmp(key, KEY_FAULTS) == 0)
        {
            st->faultsRc = decodeVersionedBlob(key, readRc, data, len, st->faults);
        }
    };

    const int scanRc = mStorage.loadAll(scanCb, &scan, mScratch, sizeof(mScratch));
    if (scanRc != 0)
    {
        LOG_ERR("DeliveryLedger single-pass storage scan failed: %d", scanRc);
        markNothingLoaded();
        return -EIO;
    }

    return applyBootScanState(&scan);
}

int DeliveryLedger::applyBootScanState(const void *scanPtr)
{
    const auto &scan = *static_cast<const BootScanState *>(scanPtr);
    const bool firstBoot = !scan.foundAnyKey;
    const auto check = [this, firstBoot](int rc, uint8_t corruptFlag) {
        // The first boot stores every entry, so later a missing one was lost
        if (rc != 0 && !(firstBoot && rc == -ENOENT))
        {
            mCorruptKeysMask |= corruptFlag;
        }
    };

    check(useLimits(scan.limitsRc, scan.limits), CORRUPT_LIMITS);
    check(useBasalProfile(scan.basalRc, scan.basal), CORRUPT_BASAL);
    check(usePlungerState(scan.plungerRc, scan.plunger), CORRUPT_PLUNGER);
    check(useInFlight(scan.inFlightRc, scan.inFlight), CORRUPT_INFLIGHT);
    check(useLatchedFaults(scan.faultsRc, scan.faults.latchedFaultMask), CORRUPT_FAULTS);
    (void)clampBasalToLimits(); // If saving fails, the next boot does it again

    applyLoadedTimeZone(scan.timeZoneRc, &scan.timeZone);
    applyLoadedTherapyStopped(scan.therapyStoppedRc, scan.therapyStopped.code, firstBoot);

    const int shiftRc = useMissedShift(scan.shiftRc, scan.shift.totalSec);
    check(finalizeLoadedHistory(shiftRc, scan.histRc), CORRUPT_HISTORY);
    finishLogPageScan(scan.foundAnyLogPage, scan.maxLastLogSeq, scan.corruptLogPagesMask);

    keepNextDeliveryIdAfterInFlight();
    if (firstBoot)
    {
        storeFirstBootState();
    }
    return (mCorruptKeysMask != 0U) ? -EIO : 0;
}

void DeliveryLedger::storeFirstBootState()
{
    const auto check = [this](int rc, uint8_t corruptFlag) {
        if (rc != 0)
        {
            LOG_ERR("Failed to store the first state (entry 0x%02x): %d", static_cast<unsigned>(corruptFlag), rc);
            mCorruptKeysMask |= corruptFlag;
        }
    };
    if (saveTherapyStopped(mTherapyStopped) != 0)
    {
        LOG_ERR("Failed to store the therapy state; the next boot counts as stopped");
    }
    check(saveSafetyLimits(mLimits), CORRUPT_LIMITS);
    check(saveBasalProfile(mBasalProfile), CORRUPT_BASAL);
    check(savePlungerState(mPlungerState), CORRUPT_PLUNGER);
    check(persistInFlight(), CORRUPT_INFLIGHT);
    check(persistHistory(), CORRUPT_HISTORY);
    check(saveLatchedFaults(mLatchedFaultMask), CORRUPT_FAULTS);
}

int DeliveryLedger::useLimits(int rc, const SafetyLimits &loaded)
{
    if (rc != 0)
    {
        return rc;
    }
    if (!loaded.isValid())
    {
        LOG_ERR("Stored safety limits are not valid");
        return -EILSEQ;
    }
    mLimits = loaded;
    return 0;
}

int DeliveryLedger::useBasalProfile(int rc, const BasalProfile &loaded)
{
    if (rc != 0)
    {
        return rc;
    }
    if (!loaded.isValid(SafetyLimits::HARD_MAX_BASAL_RATE_UPH))
    {
        LOG_ERR("Stored basal profile is not valid");
        return -EILSEQ;
    }
    mBasalProfile = loaded;
    return 0;
}

int DeliveryLedger::usePlungerState(int rc, const PlungerState &loaded)
{
    if (rc != 0)
    {
        return rc;
    }
    if (!std::isfinite(loaded.reservoirUnits) || loaded.reservoirUnits < 0.0f)
    {
        LOG_ERR("Stored plunger state is not valid");
        return -EILSEQ;
    }
    mPlungerState = loaded;
    return 0;
}

int DeliveryLedger::useInFlight(int rc, const InFlightDelivery &loaded)
{
    if (rc != 0)
    {
        return rc;
    }
    if (!std::isfinite(loaded.requestedUnits) || !std::isfinite(loaded.reportedDeliveredUnits) ||
        !std::isfinite(loaded.startReservoirUnits))
    {
        LOG_ERR("Stored interrupted delivery is not valid");
        return -EILSEQ;
    }
    mInFlight = loaded;
    return 0;
}

int DeliveryLedger::useLatchedFaults(int rc, uint8_t loadedMask)
{
    if (rc != 0)
    {
        return rc;
    }
    if ((loadedMask & ~FaultLockoutFlags::PERSISTED_MASK) != 0U)
    {
        LOG_ERR("Stored fault lockouts are not valid (0x%02x)", static_cast<unsigned>(loadedMask));
        return -EILSEQ;
    }
    mLatchedFaultMask = loadedMask;
    return 0;
}

int DeliveryLedger::useMissedShift(int rc, int64_t totalSec)
{
    mMissedShiftLoaded = false;
    mMissedShiftSec = 0;
    if (rc != 0 && rc != -ENOENT)
    {
        return rc;
    }
    mMissedShiftSec = (rc == 0) ? totalSec : 0;
    mMissedShiftStored = rc == 0;
    mMissedShiftLoaded = true;
    return 0;
}

int DeliveryLedger::clampBasalToLimits()
{
    if ((mCorruptKeysMask & (CORRUPT_LIMITS | CORRUPT_BASAL)) != 0U)
    {
        return 0; // Never change the profile because of limits that are not the user's
    }
    if (mBasalProfile.isValid(mLimits.maxBasalRateUph))
    {
        return 0;
    }
    LOG_WRN("Stored basal profile exceeds maxBasalRateUph (%.2f); clamping",
            static_cast<double>(mLimits.maxBasalRateUph));
    for (uint8_t i = 0U; i < mBasalProfile.segmentCount && i < mBasalProfile.segments.size(); ++i)
    {
        mBasalProfile.segments[i].rateUph = std::min(mBasalProfile.segments[i].rateUph, mLimits.maxBasalRateUph);
    }
    mBasalProfileClamped = true;
    return writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), KEY_BASAL, mBasalProfile);
}

int DeliveryLedger::loadHistory()
{
    const int shiftRc = loadMissedShift();
    const int historyRc = readHistory();
    return finalizeLoadedHistory(shiftRc, historyRc);
}

int DeliveryLedger::finalizeLoadedHistory(int shiftRc, int historyRc)
{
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
    if (!mMissedShiftStored && mAppliedShiftSec != 0)
    {
        // The total was lost. These timestamps already contain it, so keep them.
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
    MissedShiftBlob loaded{};
    const int rc = readVersionedFromScratch(mStorage, mScratch, sizeof(mScratch), KEY_HISTORY_SHIFT, loaded);
    return useMissedShift(rc, loaded.totalSec);
}

int DeliveryLedger::storeMissedShift(int64_t totalSec)
{
    const int rc =
        writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), KEY_HISTORY_SHIFT, MissedShiftBlob{totalSec});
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
    const int histRc = mStorage.read(KEY_HISTORY, mScratch, sizeof(VersionedBlob<HistoryBlob>), histLen);
    return parseHistoryBlob(histRc, mScratch, histLen);
}

int DeliveryLedger::parseHistoryBlob(int histRc, const void *data, size_t histLen)
{
    const int rc = checkBlob<HistoryBlob>(KEY_HISTORY, histRc, data, histLen);
    if (rc != 0)
    {
        return rc;
    }
    const auto &histBlob = *static_cast<const VersionedBlob<HistoryBlob> *>(data);
    const HistoryBlob &history = histBlob.payload;
    if (history.bolusCount > MAX_RECENT_BOLUSES || history.bolusHead >= MAX_RECENT_BOLUSES ||
        history.basalCount > MAX_BASAL_BUCKETS || history.basalHead >= MAX_BASAL_BUCKETS ||
        !std::isfinite(history.totalConfirmedUnits) || history.totalConfirmedUnits < 0.0f ||
        !std::isfinite(history.dailyBolusUnits) || history.dailyBolusUnits < 0.0f ||
        !std::isfinite(history.dailyBasalUnits) || history.dailyBasalUnits < 0.0f || history.nextDeliveryId < 1U ||
        !std::isfinite(history.deliveredBolusUnits) || history.deliveredBolusUnits < 0.0 ||
        !std::isfinite(history.deliveredBasalUnits) || history.deliveredBasalUnits < 0.0)
    {
        LOG_ERR("Stored history is not valid");
        return -EILSEQ;
    }
    mTotalConfirmedUnits = history.totalConfirmedUnits;
    mNextDeliveryId = history.nextDeliveryId;
    mLastCommittedDeliveryId = history.lastCommittedDeliveryId;
    mPersistedCommittedDeliveryId = history.lastCommittedDeliveryId;
    mCurrentLocalDay = history.currentLocalDay;
    mDayIncomplete = (histBlob.reserved & HISTORY_DAY_INCOMPLETE) != 0U;
    mAppliedShiftSec = history.appliedShiftSec;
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
    return 0;
}

void DeliveryLedger::resetLogPageState()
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
    mLogUnsaved = false;
}

void DeliveryLedger::handleScannedLogPage(size_t pageIdx, int readRc, const void *data, size_t len, bool &foundAny,
                                          uint32_t &maxLastSeq, uint32_t &corruptMask)
{
    const int rc = checkBlob<LogPageBlob>("log page", readRc, data, len);
    if (rc == -ENOENT)
    {
        return;
    }
    if (rc == -EIO)
    {
        // Transient storage read error: preserve intact flash data and defer appends until rescan succeeds
        LOG_WRN("Transient read error on log page lg%02zu (rc=%d); preserving page", pageIdx, readRc);
        mLogLoadIncomplete = true;
        return;
    }

    const auto *pageBlob = static_cast<const VersionedBlob<LogPageBlob> *>(data);
    if (rc != 0 || pageBlob->payload.count == 0U || pageBlob->payload.count > LOG_PAGE_ENTRIES ||
        pageBlob->payload.pageIndex != pageIdx || pageBlob->payload.firstSequence == 0U)
    {
        LOG_WRN("Corrupted log page lg%02zu (len=%zu); scheduling removal", pageIdx, len);
        corruptMask |= (1U << pageIdx);
        return;
    }

    const LogPageBlob &page = pageBlob->payload;
    mLogPageMeta[pageIdx].firstSequence = page.firstSequence;
    mLogPageMeta[pageIdx].count = page.count;
    mLogPageMeta[pageIdx].valid = true;
    mPhysicalLogCount += page.count;

    const uint32_t lastSeq = page.firstSequence + static_cast<uint32_t>(page.count) - 1U;
    if (!foundAny || lastSeq > maxLastSeq)
    {
        foundAny = true;
        maxLastSeq = lastSeq;
        mActiveLogPageIdx = static_cast<uint8_t>(pageIdx);
        mActiveLogPageCount = page.count;
        mActiveLogPage = page.entries;
    }
}

void DeliveryLedger::finishLogPageScan(bool foundAny, uint32_t maxLastSeq, uint32_t corruptMask)
{
    char key[8] = {};
    for (size_t p = 0U; p < LOG_PAGE_COUNT; ++p)
    {
        if ((corruptMask & (1U << p)) != 0U)
        {
            formatLogPageKey(static_cast<uint8_t>(p), key, sizeof(key));
            (void)mStorage.remove(key);
        }
    }

    if (foundAny)
    {
        mNextSequence = maxLastSeq + 1U;
    }
}

void DeliveryLedger::loadLogPages()
{
    resetLogPageState();
    LogPageScanState scan{};
    scan.ledger = this;

    const auto scanCb = [](const char *key, int readRc, const void *data, size_t len, void *ctx) {
        auto *st = static_cast<LogPageScanState *>(ctx);
        size_t pageIdx = 0U;
        if (parseLogPageKey(key, pageIdx))
        {
            st->ledger->handleScannedLogPage(pageIdx, readRc, data, len, st->foundAny, st->maxLastSeq, st->corruptMask);
        }
    };

    const int rc = mStorage.loadAll(scanCb, &scan, mScratch, sizeof(mScratch));
    if (rc != 0)
    {
        LOG_WRN("Log page rescan failed (rc=%d); deferring appends", rc);
        mLogLoadIncomplete = true;
        return;
    }
    finishLogPageScan(scan.foundAny, scan.maxLastSeq, scan.corruptMask);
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

template <typename Load, typename Discard>
int DeliveryLedger::recoverEntry(uint8_t corruptFlag, Load load, Discard discard)
{
    if ((mCorruptKeysMask & corruptFlag) == 0U)
    {
        return 0;
    }
    int rc = load();
    if (rc == -EIO)
    {
        LOG_ERR("Entry 0x%02x still not readable; delivery stays blocked", static_cast<unsigned>(corruptFlag));
        return rc;
    }
    if (rc != 0)
    {
        LOG_ERR("Entry 0x%02x is lost (%d)", static_cast<unsigned>(corruptFlag), rc);
        rc = discard();
    }
    if (rc == 0)
    {
        mCorruptKeysMask = static_cast<uint8_t>(mCorruptKeysMask & ~corruptFlag);
    }
    return rc;
}

int DeliveryLedger::recoverSettings()
{
    const int limitsRc = recoverEntry(
        CORRUPT_LIMITS,
        [this] {
            SafetyLimits loaded{};
            const int rc = readVersionedFromScratch(mStorage, mScratch, sizeof(mScratch), KEY_LIMITS, loaded);
            return useLimits(rc, loaded);
        },
        // The lowest preset. A limit that the user had set even lower goes up, because the old value is not known.
        // So the therapy stops first, until the user resumes it.
        [this] {
            const int rc = saveTherapyStopped(true);
            return (rc != 0) ? rc : saveSafetyLimits(SafetyLimits::defaultsFor(PatientType::CHILD));
        });
    const int basalRc = recoverEntry(
        CORRUPT_BASAL,
        [this] {
            BasalProfile loaded{};
            const int rc = readVersionedFromScratch(mStorage, mScratch, sizeof(mScratch), KEY_BASAL, loaded);
            return useBasalProfile(rc, loaded);
        },
        [this] {
            BasalProfile noBasal{};
            noBasal.segmentCount = 1U;
            noBasal.segments[0] = BasalSegment{0U, 0.0f};
            return saveBasalProfile(noBasal);
        });
    const int clampRc = clampBasalToLimits();
    if (limitsRc != 0)
    {
        return limitsRc;
    }
    return (basalRc != 0) ? basalRc : clampRc;
}

int DeliveryLedger::recoverPlungerState()
{
    const int rc = recoverEntry(
        CORRUPT_PLUNGER,
        [this] {
            PlungerState loaded{};
            const int readRc = readVersionedFromScratch(mStorage, mScratch, sizeof(mScratch), KEY_PLUNGER, loaded);
            return usePlungerState(readRc, loaded);
        },
        [this] { return savePlungerState(PlungerState{}); });
    if (rc != 0)
    {
        return rc;
    }
    // Always require re-priming after a storage fault reset
    mPlungerState.primed = false;
    return writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), KEY_PLUNGER, mPlungerState);
}

int DeliveryLedger::recoverInFlight()
{
    const int rc = recoverEntry(
        CORRUPT_INFLIGHT,
        [this] {
            InFlightDelivery loaded{};
            const int readRc = readVersionedFromScratch(mStorage, mScratch, sizeof(mScratch), KEY_INFLIGHT, loaded);
            return useInFlight(readRc, loaded);
        },
        [this] {
            mInFlight = InFlightDelivery{};
            return persistInFlight();
        });
    keepNextDeliveryIdAfterInFlight();
    return rc;
}

int DeliveryLedger::recoverLatchedFaults()
{
    return recoverEntry(
        CORRUPT_FAULTS,
        [this] {
            FaultLockoutBlob loaded{};
            const int rc = readVersionedFromScratch(mStorage, mScratch, sizeof(mScratch), KEY_FAULTS, loaded);
            return useLatchedFaults(rc, loaded.latchedFaultMask);
        },
        [this] {
            mLatchedFaultMask = FaultLockoutFlags::NONE;
            return writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), KEY_FAULTS,
                                           FaultLockoutBlob{FaultLockoutFlags::NONE});
        });
}

int DeliveryLedger::resetCorruptedState(time_t now)
{
    mBasalProfileClamped = false;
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
        if (mStorageInitFailed)
        {
            return -EIO;
        }
    }

    // Recover as much as possible, also after an error. The history needs the ID of an interrupted delivery.
    const int settingsRc = recoverSettings();
    const int plungerRc = recoverPlungerState();
    const int inFlightRc = recoverInFlight();
    const int historyRc = ((mCorruptKeysMask & CORRUPT_HISTORY) != 0U) ? recoverHistory(now) : 0;
    const int faultsRc = recoverLatchedFaults();

    // Preserve healthy event log; append an audit record for the fault reset
    (void)appendLog(LedgerEventType::FAULT, 0.0f, 1U, (now > 0) ? now : 0);

    for (const int rc : {settingsRc, plungerRc, inFlightRc, historyRc, faultsRc})
    {
        if (rc != 0)
        {
            return rc;
        }
    }
    return 0;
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
    if (!std::isfinite(state.reservoirUnits) || state.reservoirUnits < 0.0f)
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
    if ((mCorruptKeysMask & CORRUPT_FAULTS) != 0U)
    {
        LOG_ERR("Not overwriting fault lockouts that could not be read");
        return -EIO; // The caller saves again after the storage reset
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

    LedgerLogEntry entry{};
    entry.sequence = mNextSequence;
    entry.detail = detail;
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

bool DeliveryLedger::ensureLogComplete()
{
    if (mLogLoadIncomplete)
    {
        loadLogPages();
    }
    return !mLogLoadIncomplete && (!mLogUnsaved || persistActiveLogPage() == 0);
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
    const int readRc = mStorage.read(key, pageBlob, sizeof(VersionedBlob<LogPageBlob>), pageLen);
    const int rc = checkBlob<LogPageBlob>(key, readRc, pageBlob, pageLen);
    if (rc != 0 || pageBlob->payload.pageIndex != pageIdx)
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
        rc = appendLog(LedgerEventType::DAILY_TOTAL, mDailyBolusUnits, static_cast<uint16_t>(mCurrentLocalDay),
                       endOfDayTs, history_detail::toMilli(mDailyBasalUnits, UINT32_MAX));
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

void DeliveryLedger::applyLoadedTherapyStopped(int loadRc, uint32_t therapyCode, bool firstBoot)
{
    // Stopped if it is missing, damaged or cannot be read: only the user may start the insulin again
    const bool isRunning = (firstBoot && loadRc == -ENOENT) || (loadRc == 0 && therapyCode == THERAPY_RUNNING_CODE);
    mTherapyStopped = !isRunning;
    mTherapyStopSaved = loadRc == 0 && therapyCode == THERAPY_STOPPED_CODE;
}

void DeliveryLedger::applyLoadedTimeZone(int loadRc, const void *zoneBlob)
{
    if (loadRc == -ENOENT)
    {
        return;
    }

    // Anything that cannot be used counts as not set: delivery then waits until the user chooses a time zone again
    mTimeZone = TimeZoneSetting{};
    if (loadRc != 0 || zoneBlob == nullptr)
    {
        return;
    }
    TimeZoneBlob blob = *static_cast<const TimeZoneBlob *>(zoneBlob);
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
    blob->payload.totalConfirmedUnits = mTotalConfirmedUnits;
    blob->payload.nextDeliveryId = mNextDeliveryId;
    blob->payload.lastCommittedDeliveryId = mLastCommittedDeliveryId;
    blob->payload.currentLocalDay = mCurrentLocalDay;
    blob->payload.dailyBolusUnits = mDailyBolusUnits;
    blob->payload.dailyBasalUnits = mDailyBasalUnits;
    blob->payload.deliveredBolusUnits = mDeliveredBolusUnits;
    blob->payload.deliveredBasalUnits = mDeliveredBasalUnits;
    blob->payload.appliedShiftSec = mAppliedShiftSec;
    blob->payload.bolusHead = static_cast<uint16_t>(mBolusHead);
    blob->payload.bolusCount = static_cast<uint16_t>(mBolusCount);
    blob->payload.basalHead = static_cast<uint16_t>(mBasalBucketHead);
    blob->payload.basalCount = static_cast<uint16_t>(mBasalBucketCount);
    blob->payload.boluses = mRecentBoluses;
    blob->payload.basalBuckets = mBasalBuckets;
    return sealAndWrite(mStorage, KEY_HISTORY, *blob, mDayIncomplete ? HISTORY_DAY_INCOMPLETE : uint16_t{0U});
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
    blob->payload.firstSequence = mLogPageMeta[mActiveLogPageIdx].firstSequence;
    blob->payload.count = mActiveLogPageCount;
    blob->payload.pageIndex = mActiveLogPageIdx;
    blob->payload.entries = mActiveLogPage;
    const int rc = sealAndWrite(mStorage, key, *blob);
    mLogUnsaved = rc != 0;
    return rc;
}

int DeliveryLedger::persistInFlight()
{
    return writeVersionedToScratch(mStorage, mScratch, sizeof(mScratch), KEY_INFLIGHT, mInFlight);
}
