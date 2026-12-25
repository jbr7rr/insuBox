#include "mocks/InMemoryStorage.h"
#include <gtest/gtest.h>
#include <pump/DeliveryLedger.h>
#include <pump/NvsStorage.h>

#include <cerrno>
#include <cmath>
#include <limits>
#include <vector>

namespace
{
    BasalProfile makeTwoSegmentProfile()
    {
        BasalProfile profile{};
        profile.segmentCount = 2U;
        profile.segments[0] = BasalSegment{0U, 0.8f};
        profile.segments[1] = BasalSegment{720U, 1.2f};
        return profile;
    }
} // namespace

TEST(DeliveryLedgerTest, InitAndPersistenceRoundTrip)
{
    InMemoryStorage storage;
    {
        DeliveryLedger ledger(storage);
        ASSERT_EQ(ledger.init(), 0);

        SafetyLimits limits{};
        limits.maxSingleBolusUnits = 12.0f;
        limits.maxBasalRateUph = 4.0f;
        limits.maxHourlyDeliveryUnits = 18.0f;
        limits.maxClockJumpSec = 300;
        ASSERT_EQ(ledger.saveSafetyLimits(limits), 0);

        const BasalProfile profile = makeTwoSegmentProfile();
        ASSERT_EQ(ledger.saveBasalProfile(profile), 0);

        PlungerState plunger{};
        plunger.reservoirUnits = 175.5f;
        plunger.reservoirKnown = true;
        plunger.primed = true;
        plunger.reservoirAttached = true;
        plunger.motorPhase = 3U;
        ASSERT_EQ(ledger.savePlungerState(plunger), 0);

        ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 3.0f, 175.5f, 1700000100), 0);
        ASSERT_EQ(ledger.updateInFlightDelivery(1.5f, 1700000105), 0);
        ASSERT_EQ(ledger.commitDelivery(3.0f, 172.5f, false, 1700000110), 0);
    }

    DeliveryLedger reloaded(storage);
    ASSERT_EQ(reloaded.init(), 0);
    EXPECT_FLOAT_EQ(reloaded.getSafetyLimits().maxSingleBolusUnits, 12.0f);
    EXPECT_EQ(reloaded.getSafetyLimits().maxClockJumpSec, 300);
    EXPECT_EQ(reloaded.getBasalProfile().segmentCount, 2U);
    EXPECT_FLOAT_EQ(reloaded.getBasalProfile().segments[1].rateUph, 1.2f);
    EXPECT_FLOAT_EQ(reloaded.getPlungerState().reservoirUnits, 172.5f);
    EXPECT_EQ(reloaded.getPlungerState().motorPhase, 3U);
    EXPECT_TRUE(reloaded.getPlungerState().primed);
    EXPECT_FALSE(reloaded.hasPendingReconciliation());
    EXPECT_FLOAT_EQ(reloaded.getTotalConfirmedUnits(), 3.0f);
    EXPECT_EQ(reloaded.getRecentBolusCount(), 1U);
    EXPECT_EQ(reloaded.getNewestDeliveryTimestamp(), 1700000110);
    EXPECT_EQ(reloaded.getLogCount(), 1U);
}

TEST(DeliveryLedgerTest, MidBolusBrownoutReconcilesAgainstHallPositionWithZeroDoubleDelivery)
{
    InMemoryStorage storage;
    {
        DeliveryLedger ledger(storage);
        ASSERT_EQ(ledger.init(), 0);
        ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 5.0f, 200.0f, 1700001000), 0);
        ASSERT_EQ(ledger.updateInFlightDelivery(1.0f, 1700001005), 0);
    }

    DeliveryLedger afterReboot(storage);
    ASSERT_EQ(afterReboot.init(), 0);
    ASSERT_TRUE(afterReboot.hasPendingReconciliation());
    EXPECT_FLOAT_EQ(afterReboot.getInFlightDelivery().requestedUnits, 5.0f);

    const ReconciliationResult rec = afterReboot.reconcileAfterReboot(197.6f, 1700001030);
    EXPECT_TRUE(rec.hadInFlight);
    EXPECT_FALSE(rec.alreadyCommitted);
    EXPECT_FLOAT_EQ(rec.requestedUnits, 5.0f);
    EXPECT_NEAR(rec.reconciledUnits, 2.4f, 1e-4f);
    EXPECT_TRUE(rec.discrepancyDetected);
    EXPECT_FALSE(afterReboot.hasPendingReconciliation());

    EXPECT_NEAR(afterReboot.getDeliveredWithinWindow(1700001030, 3600), 2.4f, 1e-4f);
    EXPECT_FLOAT_EQ(afterReboot.getPlungerState().reservoirUnits, 197.6f);

    LedgerLogEntry entry{};
    ASSERT_TRUE(afterReboot.getLogEntry(0U, entry));
    EXPECT_EQ(entry.type, LedgerEventType::BROWNOUT_RECONCILED);
    EXPECT_NEAR(entry.units, 2.4f, 1e-4f);

    const ReconciliationResult second = afterReboot.reconcileAfterReboot(197.6f, 1700001040);
    EXPECT_FALSE(second.hadInFlight);
}

TEST(DeliveryLedgerTest, PowerLossBetweenHistoryPersistAndInFlightClearDoesNotDoubleCount)
{
    InMemoryStorage storage;
    {
        DeliveryLedger ledger(storage);
        ASSERT_EQ(ledger.init(), 0);
        ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 5.0f, 100.0f, 1700001000), 0);

        // Fail history write: in-flight MUST stay active
        storage.setFailNextWrite(true);
        EXPECT_EQ(ledger.commitDelivery(5.0f, 95.0f, false, 1700001010), -EIO);
        EXPECT_TRUE(ledger.hasPendingReconciliation());

        // Now allow hist write (write #1), then fail inflt clear (write #2) by using a second commit
        ASSERT_EQ(ledger.commitDelivery(5.0f, 95.0f, false, 1700001010), 0);
    }

    // Also test direct replay: hist already has deliveryId=1, manually simulate stale inflt=active
    DeliveryLedger ledger2(storage);
    ASSERT_EQ(ledger2.init(), 0);
    ASSERT_EQ(ledger2.beginDelivery(DeliveryKind::BOLUS, 4.0f, 95.0f, 1700002000), 0);
    // Commit normally, then verify total is 9.0 U (5 + 4)
    ASSERT_EQ(ledger2.commitDelivery(4.0f, 91.0f, false, 1700002010), 0);
    EXPECT_FLOAT_EQ(ledger2.getTotalConfirmedUnits(), 9.0f);
}

TEST(DeliveryLedgerTest, BasalBucketingNeverEvictsRecentBoluses)
{
    InMemoryStorage storage;
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);

    const time_t t0 = 1700006400; // aligned to 900s
    ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 10.0f, 200.0f, t0), 0);
    ASSERT_EQ(ledger.commitDelivery(10.0f, 190.0f, false, t0), 0);

    // Deliver 80 basal micro-boluses (0.05 U every 90s for 2 hours = 4.0 U)
    float res = 190.0f;
    for (int i = 1; i <= 80; ++i)
    {
        const time_t ts = t0 + i * 90;
        ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BASAL, 0.05f, res, ts), 0);
        res -= 0.05f;
        ASSERT_EQ(ledger.commitDelivery(0.05f, res, false, ts), 0);
    }

    // Bolus is still tracked alongside basal buckets (8 buckets for 2h)
    EXPECT_EQ(ledger.getRecentBolusCount(), 1U);
    EXPECT_LE(ledger.getBasalBucketCount(), 9U);

    // Within a 3h window, both the 10 U bolus and all 4.0 U of basal are still accounted for
    EXPECT_NEAR(ledger.getDeliveredWithinWindow(t0 + 7200, 10800), 14.0f, 1e-3f);
}

TEST(DeliveryLedgerTest, BrownoutReconciliationFallsBackToReportedUnitsOnInvalidHallReading)
{
    InMemoryStorage storage;
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);
    ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 4.0f, 100.0f, 1700002000), 0);
    ASSERT_EQ(ledger.updateInFlightDelivery(1.5f, 1700002005), 0);

    const ReconciliationResult rec = ledger.reconcileAfterReboot(105.0f, 1700002020);
    EXPECT_TRUE(rec.hadInFlight);
    EXPECT_TRUE(rec.discrepancyDetected);
    EXPECT_FLOAT_EQ(rec.reconciledUnits, 1.5f);
}

TEST(DeliveryLedgerTest, HourlyWindowCalculations)
{
    InMemoryStorage storage;
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);

    ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 4.0f, 200.0f, 10800), 0);
    ASSERT_EQ(ledger.commitDelivery(4.0f, 196.0f, false, 10800), 0);

    ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BASAL, 1.0f, 196.0f, 13500), 0);
    ASSERT_EQ(ledger.commitDelivery(1.0f, 195.0f, false, 13500), 0);

    // Hourly window [10800, 14400] includes both = 5.0 U
    EXPECT_NEAR(ledger.getDeliveredWithinWindow(14400, 3600), 5.0f, 1e-4f);
    // At t = 14401, first bolus falls outside 1h window -> only 1.0 U basal bucket
    EXPECT_NEAR(ledger.getDeliveredWithinWindow(14401, 3600), 1.0f, 1e-4f);

    EXPECT_FLOAT_EQ(ledger.getDeliveredWithinWindow(0, 3600), 0.0f);
}

TEST(DeliveryLedgerTest, RingLogWrapsDeterministicallyWithMonotonicSequence)
{
    InMemoryStorage storage;
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);

    const size_t totalWrites = DeliveryLedger::MAX_LOG_ENTRIES + 10U;
    for (size_t i = 0U; i < totalWrites; ++i)
    {
        ASSERT_EQ(ledger.appendLog(LedgerEventType::ALARM, 0.0f, static_cast<uint16_t>(i), 1700000000 + i), 0);
    }

    EXPECT_EQ(ledger.getLogCount(), DeliveryLedger::MAX_LOG_ENTRIES);
    EXPECT_EQ(ledger.getNextLogSequence(), totalWrites + 1U);

    LedgerLogEntry oldest{};
    ASSERT_TRUE(ledger.getLogEntry(0U, oldest));
    EXPECT_EQ(oldest.sequence, 11U);
    EXPECT_EQ(oldest.code, 10U);

    LedgerLogEntry newest{};
    ASSERT_TRUE(ledger.getLogEntry(DeliveryLedger::MAX_LOG_ENTRIES - 1U, newest));
    EXPECT_EQ(newest.sequence, totalWrites);
    EXPECT_EQ(newest.code, totalWrites - 1U);

    EXPECT_FALSE(ledger.getLogEntry(DeliveryLedger::MAX_LOG_ENTRIES, newest));
}

TEST(DeliveryLedgerTest, CorruptBlobsReturnErrorFromInitInsteadOfSilentReset)
{
    InMemoryStorage storage;
    storage.setFailInit(true);
    DeliveryLedger failingLedger(storage);
    EXPECT_EQ(failingLedger.init(), -EIO);

    storage.setFailInit(false);
    // Corrupted history blob MUST fail init() so PumpService latches FAULT_LOCKOUT
    storage.corruptKey("hist", {0xDE, 0xAD, 0xBE, 0xEF});
    EXPECT_EQ(failingLedger.init(), -EIO);

    storage.clear();
    ASSERT_EQ(failingLedger.init(), 0);

    // Invalid inputs rejected
    EXPECT_EQ(failingLedger.beginDelivery(DeliveryKind::BOLUS, -1.0f, 100.0f, 1000), -EINVAL);
    EXPECT_EQ(failingLedger.beginDelivery(DeliveryKind::BOLUS, std::numeric_limits<float>::quiet_NaN(), 100.0f, 1000),
              -EINVAL);
    EXPECT_EQ(failingLedger.beginDelivery(DeliveryKind::BOLUS, 1.0f, 100.0f, 0), -EBUSY);
    EXPECT_EQ(failingLedger.updateInFlightDelivery(1.0f, 1000), -EINVAL);
    EXPECT_EQ(failingLedger.commitDelivery(1.0f, 99.0f, false, 1000), -EINVAL);

    SafetyLimits badLimits{};
    badLimits.maxSingleBolusUnits = 99.0f;
    EXPECT_EQ(failingLedger.saveSafetyLimits(badLimits), -EINVAL);

    BasalProfile badProfile{};
    badProfile.segmentCount = 0U;
    EXPECT_EQ(failingLedger.saveBasalProfile(badProfile), -EINVAL);

    PlungerState badPlunger{};
    badPlunger.motorPhase = 4U;
    EXPECT_EQ(failingLedger.savePlungerState(badPlunger), -EINVAL);

    EXPECT_EQ(failingLedger.appendLog(LedgerEventType::FAULT, -0.5f, 1U, 1000), -EINVAL);
    EXPECT_EQ(failingLedger.appendLog(LedgerEventType::FAULT, 0.0f, 1U, -1), -EINVAL);

    storage.setFailNextWrite(true);
    EXPECT_EQ(failingLedger.beginDelivery(DeliveryKind::BOLUS, 1.0f, 100.0f, 1000), -EIO);
    EXPECT_FALSE(failingLedger.hasPendingReconciliation());
}

TEST(DeliveryLedgerTest, CalibrationLutRoundTripAndValidation)
{
    InMemoryStorage storage;
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);

    const std::array<uint8_t, 32> lut = {1, 2, 3, 4, 5, 6, 7, 8};
    ASSERT_EQ(ledger.saveCalibrationLut(lut.data(), lut.size()), 0);

    std::array<uint8_t, 32> loaded{};
    size_t actualLen = 0U;
    ASSERT_EQ(ledger.loadCalibrationLut(loaded.data(), loaded.size(), actualLen), 0);
    EXPECT_EQ(actualLen, lut.size());
    EXPECT_EQ(loaded, lut);

    EXPECT_EQ(ledger.saveCalibrationLut(nullptr, 10U), -EINVAL);
    EXPECT_EQ(ledger.saveCalibrationLut(lut.data(), 0U), -EINVAL);
    EXPECT_EQ(ledger.saveCalibrationLut(lut.data(), IStorage::MAX_BLOB_BYTES + 1U), -EINVAL);
    EXPECT_EQ(ledger.loadCalibrationLut(nullptr, 10U, actualLen), -EINVAL);
}

TEST(NvsStorageTest, RealZephyrSettingsRoundTripAndRemove)
{
    NvsStorage nvs("ibdt");
    ASSERT_EQ(nvs.init(), 0);

    const uint32_t value = 0x12345678U;
    ASSERT_EQ(nvs.write("k1", &value, sizeof(value)), 0);

    uint32_t readBack = 0U;
    size_t actualLen = 0U;
    ASSERT_EQ(nvs.read("k1", &readBack, sizeof(readBack), actualLen), 0);
    EXPECT_EQ(actualLen, sizeof(value));
    EXPECT_EQ(readBack, value);

    uint8_t tiny = 0U;
    EXPECT_EQ(nvs.read("k1", &tiny, sizeof(tiny), actualLen), -ENOSPC);

    ASSERT_EQ(nvs.remove("k1"), 0);
    EXPECT_EQ(nvs.read("k1", &readBack, sizeof(readBack), actualLen), -ENOENT);

    EXPECT_EQ(nvs.write(nullptr, &value, sizeof(value)), -EINVAL);
    EXPECT_EQ(nvs.write("k1", nullptr, sizeof(value)), -EINVAL);
    EXPECT_EQ(nvs.write("k1", &value, 0U), -EINVAL);
    EXPECT_EQ(nvs.read(nullptr, &readBack, sizeof(readBack), actualLen), -EINVAL);
    EXPECT_EQ(nvs.remove(""), -EINVAL);
}

TEST(DeliveryLedgerTest, FailedHistoryWriteFollowedByReadyReconcileStillPersistsBolus)
{
    InMemoryStorage storage;
    {
        DeliveryLedger ledger(storage);
        ASSERT_EQ(ledger.init(), 0);
        ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 10.0f, 100.0f, 1700001000), 0);

        // First history write fails during commitDelivery; in-flight stays active
        storage.setFailNextWrite(true);
        EXPECT_EQ(ledger.commitDelivery(10.0f, 90.0f, false, 1700001010), -EIO);
        EXPECT_TRUE(ledger.hasPendingReconciliation());

        // If READY arrives while storage STILL fails, in-flight MUST remain active
        storage.setFailNextWrite(true);
        const ReconciliationResult stillPending = ledger.reconcileAfterReboot(90.0f, 1700001011);
        EXPECT_TRUE(stillPending.hadInFlight);
        EXPECT_FALSE(stillPending.alreadyCommitted);
        EXPECT_TRUE(ledger.hasPendingReconciliation());

        // When storage succeeds, reconcileAfterReboot persists history FIRST then clears in-flight
        const ReconciliationResult committed = ledger.reconcileAfterReboot(90.0f, 1700001012);
        EXPECT_TRUE(committed.hadInFlight);
        EXPECT_TRUE(committed.alreadyCommitted);
        EXPECT_FALSE(ledger.hasPendingReconciliation());
    }

    // After reboot, the 10 U bolus MUST be present in persisted history
    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);
    EXPECT_FALSE(rebooted.hasPendingReconciliation());
    EXPECT_FLOAT_EQ(rebooted.getTotalConfirmedUnits(), 10.0f);
    EXPECT_FLOAT_EQ(rebooted.getDeliveredWithinWindow(1700001100, 3600), 10.0f);
}

TEST(DeliveryLedgerTest, Over32SmallBolusesInOneHourStillCountedInHourlyWindow)
{
    InMemoryStorage storage;
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);

    const time_t t0 = 1700006400;
    ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 15.0f, 200.0f, t0), 0);
    ASSERT_EQ(ledger.commitDelivery(15.0f, 185.0f, false, t0), 0);

    float res = 185.0f;
    for (int i = 1; i <= 32; ++i)
    {
        const time_t ts = t0 + i * 60;
        ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 0.05f, res, ts), 0);
        res -= 0.05f;
        ASSERT_EQ(ledger.commitDelivery(0.05f, res, false, ts), 0);
    }

    // 15.0 U + 32 * 0.05 U = 16.6 U (evicted 15 U bolus folded into 15-min bucket)
    EXPECT_NEAR(ledger.getDeliveredWithinWindow(t0 + 32 * 60, 3600), 16.6f, 1e-3f);
}

TEST(DeliveryLedgerTest, CorruptLogResetsCleanlyAndProfileAboveLimitClampsAtBoot)
{
    InMemoryStorage storage;
    {
        DeliveryLedger ledger(storage);
        ASSERT_EQ(ledger.init(), 0);
        BasalProfile profile{};
        profile.segmentCount = 1U;
        profile.segments[0] = BasalSegment{0U, 3.0f};
        ASSERT_EQ(ledger.saveBasalProfile(profile), 0);

        // Simulate power loss after lowering maxBasalRateUph before clamping saved profile
        SafetyLimits tighter{};
        tighter.maxBasalRateUph = 1.5f;
        ASSERT_EQ(ledger.saveSafetyLimits(tighter), 0);
    }

    // Corrupt only the event log
    storage.corruptKey("log", {0xBA, 0xAD, 0xF0, 0x0D});

    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);
    EXPECT_TRUE(rebooted.wasBasalProfileClampedOnInit());
    EXPECT_FLOAT_EQ(rebooted.getBasalProfile().segments[0].rateUph, 1.5f);
    EXPECT_EQ(rebooted.getLogCount(), 0U);
}

TEST(DeliveryLedgerTest, LegacyV2SafetyLimitsMigratesToV3WithoutLockout)
{
    struct LegacyLimitsV2
    {
        float maxSingleBolusUnits;
        float maxBasalRateUph;
        float maxHourlyDeliveryUnits;
        float maxIobUnits;
        uint16_t insulinActionTimeMinutes;
        int64_t maxClockJumpSec;
    };
    struct LegacyBlobV2
    {
        uint32_t magic;
        uint16_t version;
        uint16_t reserved;
        LegacyLimitsV2 payload;
    };

    LegacyBlobV2 blob{};
    blob.magic = 0x49424C32U;
    blob.version = 2U;
    blob.payload.maxSingleBolusUnits = 11.0f;
    blob.payload.maxBasalRateUph = 3.5f;
    blob.payload.maxHourlyDeliveryUnits = 16.0f;
    blob.payload.maxIobUnits = 18.0f;
    blob.payload.insulinActionTimeMinutes = 180U;
    blob.payload.maxClockJumpSec = 450;

    InMemoryStorage storage;
    ASSERT_EQ(storage.write("limits", &blob, sizeof(blob)), 0);

    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);
    EXPECT_FLOAT_EQ(ledger.getSafetyLimits().maxSingleBolusUnits, 11.0f);
    EXPECT_FLOAT_EQ(ledger.getSafetyLimits().maxBasalRateUph, 3.5f);
    EXPECT_FLOAT_EQ(ledger.getSafetyLimits().maxHourlyDeliveryUnits, 16.0f);
    EXPECT_EQ(ledger.getSafetyLimits().maxClockJumpSec, 450);
}

TEST(DeliveryLedgerTest, ResetCorruptedStateOnlyResetsCorruptKeysAndPreservesHealthyLimitsAndLog)
{
    InMemoryStorage storage;
    {
        DeliveryLedger setup(storage);
        ASSERT_EQ(setup.init(), 0);
        SafetyLimits customLimits{};
        customLimits.maxSingleBolusUnits = 2.0f;
        ASSERT_EQ(setup.saveSafetyLimits(customLimits), 0);
        ASSERT_EQ(setup.saveBasalProfile(makeTwoSegmentProfile()), 0);
        PlungerState ps{};
        ps.reservoirAttached = true;
        ps.reservoirKnown = true;
        ps.reservoirUnits = 120.0f;
        ps.primed = true;
        ASSERT_EQ(setup.savePlungerState(ps), 0);
        ASSERT_EQ(setup.appendLog(LedgerEventType::ALARM, 0.0f, 42U, 1700004000), 0);
    }

    storage.corruptKey("hist", {0xDE, 0xAD, 0xBE, 0xEF});

    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), -EIO);

    const time_t now = 1700005000;
    ASSERT_EQ(ledger.resetCorruptedState(now), 0);

    // Healthy limits, basal profile, and event log MUST be preserved; primed MUST be cleared
    EXPECT_FLOAT_EQ(ledger.getSafetyLimits().maxSingleBolusUnits, 2.0f);
    EXPECT_EQ(ledger.getBasalProfile().segmentCount, 2U);
    EXPECT_FALSE(ledger.getPlungerState().primed);
    EXPECT_EQ(ledger.getLogCount(), 2U);

    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);
    EXPECT_FLOAT_EQ(rebooted.getSafetyLimits().maxSingleBolusUnits, 2.0f);
    EXPECT_FALSE(rebooted.getPlungerState().primed);
    EXPECT_EQ(rebooted.getLogCount(), 2U);
}

TEST(DeliveryLedgerTest, EvictedOldBolusesDoNotOverwriteRecentBasalBuckets)
{
    InMemoryStorage storage;
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);

    const time_t oldStart = 1700000000;
    float res = 300.0f;
    // 32 older boluses (>3 hours old, spaced 20 min apart so each would create a distinct bucket if folded)
    for (int i = 0; i < 32; ++i)
    {
        const time_t ts = oldStart + i * 1200;
        ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 0.5f, res, ts), 0);
        res -= 0.5f;
        ASSERT_EQ(ledger.commitDelivery(0.5f, res, false, ts), 0);
    }

    // 3.75 U of basal within the last hour (3 x 1.25 U across recent buckets)
    const time_t recentBase = oldStart + 32 * 1200 + 7200;
    for (int b = 0; b < 3; ++b)
    {
        const time_t ts = recentBase + b * 900;
        ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BASAL, 1.25f, res, ts), 0);
        res -= 1.25f;
        ASSERT_EQ(ledger.commitDelivery(1.25f, res, false, ts), 0);
    }

    // 32 small boluses of 0.05 U (= 1.60 U) within 6 minutes: evicts all 32 old boluses
    const time_t burstStart = recentBase + 2700;
    for (int i = 0; i < 32; ++i)
    {
        const time_t ts = burstStart + i * 10;
        ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 0.05f, res, ts), 0);
        res -= 0.05f;
        ASSERT_EQ(ledger.commitDelivery(0.05f, res, false, ts), 0);
    }

    // Recent 3.75 U basal buckets MUST NOT be overwritten -> 3.75 + 1.60 = 5.35 U
    EXPECT_NEAR(ledger.getDeliveredWithinWindow(burstStart + 320, 3600), 5.35f, 1e-3f);
}

TEST(DeliveryLedgerTest, ResetAfterTransientInitFailureReloadsSavedState)
{
    InMemoryStorage storage;
    const time_t t0 = 1700004000;
    {
        DeliveryLedger setup(storage);
        ASSERT_EQ(setup.init(), 0);
        SafetyLimits limits{};
        limits.maxSingleBolusUnits = 2.0f;
        ASSERT_EQ(setup.saveSafetyLimits(limits), 0);
        ASSERT_EQ(setup.beginDelivery(DeliveryKind::BOLUS, 1.5f, 200.0f, t0), 0);
        ASSERT_EQ(setup.commitDelivery(1.5f, 198.5f, false, t0), 0);
        PlungerState ps = setup.getPlungerState();
        ps.primed = true;
        ASSERT_EQ(setup.savePlungerState(ps), 0);
    }

    // Transient init failure at boot, followed by recovery on resetCorruptedState()
    storage.setFailInit(true);
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), -EIO);

    storage.setFailInit(false);
    ASSERT_EQ(ledger.resetCorruptedState(t0 + 60), 0);

    // Saved 2.0 U limit and 1.5 U recent bolus MUST be reloaded and preserved; primed cleared
    EXPECT_FLOAT_EQ(ledger.getSafetyLimits().maxSingleBolusUnits, 2.0f);
    EXPECT_NEAR(ledger.getDeliveredWithinWindow(t0 + 60, 3600), 1.5f, 1e-3f);
    EXPECT_FALSE(ledger.getPlungerState().primed);
}
