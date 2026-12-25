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
        limits.maxIobUnits = 20.0f;
        limits.insulinActionMinutes = 240U;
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

    // Reload from same storage (simulates clean reboot)
    DeliveryLedger reloaded(storage);
    ASSERT_EQ(reloaded.init(), 0);
    EXPECT_FLOAT_EQ(reloaded.getSafetyLimits().maxSingleBolusUnits, 12.0f);
    EXPECT_EQ(reloaded.getSafetyLimits().insulinActionMinutes, 240U);
    EXPECT_EQ(reloaded.getBasalProfile().segmentCount, 2U);
    EXPECT_FLOAT_EQ(reloaded.getBasalProfile().segments[1].rateUph, 1.2f);
    EXPECT_FLOAT_EQ(reloaded.getPlungerState().reservoirUnits, 172.5f);
    EXPECT_EQ(reloaded.getPlungerState().motorPhase, 3U);
    EXPECT_TRUE(reloaded.getPlungerState().primed);
    EXPECT_FALSE(reloaded.hasPendingReconciliation());
    EXPECT_FLOAT_EQ(reloaded.getTotalConfirmedUnits(), 3.0f);
    EXPECT_EQ(reloaded.getRecentDeliveryCount(), 1U);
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
        // Simulated sudden brownout: motor physically moved 2.4 U before power died,
        // so Hall sensor now reads 197.6 U, while last persisted progress was 1.0 U.
    }

    DeliveryLedger afterReboot(storage);
    ASSERT_EQ(afterReboot.init(), 0);
    ASSERT_TRUE(afterReboot.hasPendingReconciliation());
    EXPECT_FLOAT_EQ(afterReboot.getInFlightDelivery().requestedUnits, 5.0f);

    const ReconciliationResult rec = afterReboot.reconcileAfterReboot(197.6f, 1700001030);
    EXPECT_TRUE(rec.hadInFlight);
    EXPECT_FLOAT_EQ(rec.requestedUnits, 5.0f);
    EXPECT_NEAR(rec.reconciledUnits, 2.4f, 1e-4f);
    EXPECT_TRUE(rec.discrepancyDetected);
    EXPECT_FALSE(afterReboot.hasPendingReconciliation());

    // Reconciled insulin counts immediately toward hourly & IOB windows
    EXPECT_NEAR(afterReboot.getDeliveredWithinWindow(1700001030, 3600), 2.4f, 1e-4f);
    EXPECT_NEAR(afterReboot.getLinearIob(1700001030, 180), 2.4f, 1e-4f);
    EXPECT_FLOAT_EQ(afterReboot.getPlungerState().reservoirUnits, 197.6f);

    LedgerLogEntry entry{};
    ASSERT_TRUE(afterReboot.getLogEntry(0U, entry));
    EXPECT_EQ(entry.type, LedgerEventType::BROWNOUT_RECONCILED);
    EXPECT_NEAR(entry.units, 2.4f, 1e-4f);

    // Calling reconcile again is a safe no-op
    const ReconciliationResult second = afterReboot.reconcileAfterReboot(197.6f, 1700001040);
    EXPECT_FALSE(second.hadInFlight);
}

TEST(DeliveryLedgerTest, BrownoutReconciliationFallsBackToReportedUnitsOnInvalidHallReading)
{
    InMemoryStorage storage;
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);
    ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 4.0f, 100.0f, 1700002000), 0);
    ASSERT_EQ(ledger.updateInFlightDelivery(1.5f, 1700002005), 0);

    // Hall reading higher than start (e.g. sensor glitch or swapped cartridge)
    const ReconciliationResult rec = ledger.reconcileAfterReboot(105.0f, 1700002020);
    EXPECT_TRUE(rec.hadInFlight);
    EXPECT_TRUE(rec.discrepancyDetected);
    EXPECT_FLOAT_EQ(rec.reconciledUnits, 1.5f);
}

TEST(DeliveryLedgerTest, LinearIobAndHourlyWindowCalculations)
{
    InMemoryStorage storage;
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);

    ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 4.0f, 200.0f, 10000), 0);
    ASSERT_EQ(ledger.commitDelivery(4.0f, 196.0f, false, 10000), 0);

    ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BASAL, 1.0f, 196.0f, 13000), 0);
    ASSERT_EQ(ledger.commitDelivery(1.0f, 195.0f, false, 13000), 0);

    // At t = 13600 (60 min after first bolus, 10 min after basal)
    // Hourly window [10000, 13600] includes both = 5.0 U
    EXPECT_NEAR(ledger.getDeliveredWithinWindow(13600, 3600), 5.0f, 1e-4f);
    // At t = 13601, first bolus falls outside 1h window -> only 1.0 U
    EXPECT_NEAR(ledger.getDeliveredWithinWindow(13601, 3600), 1.0f, 1e-4f);

    // Linear IOB with 180 min (10800 s) DIA at t = 15400 (90 min after 4.0 U -> 2.0 U; 40 min after 1.0 U -> 7/9 U)
    const float expectedIob = 4.0f * (5400.0f / 10800.0f) + 1.0f * (8400.0f / 10800.0f);
    EXPECT_NEAR(ledger.getLinearIob(15400, 180U), expectedIob, 1e-3f);

    // Invalid query args return 0
    EXPECT_FLOAT_EQ(ledger.getDeliveredWithinWindow(0, 3600), 0.0f);
    EXPECT_FLOAT_EQ(ledger.getLinearIob(0, 180U), 0.0f);
    EXPECT_FLOAT_EQ(ledger.getLinearIob(15400, 0U), 0.0f);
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

TEST(DeliveryLedgerTest, RejectsInvalidParametersAndHandlesStorageErrorsAndCorruption)
{
    InMemoryStorage storage;
    storage.setFailInit(true);
    DeliveryLedger failingLedger(storage);
    EXPECT_EQ(failingLedger.init(), -EIO);

    storage.setFailInit(false);
    // Inject corrupted blobs before init
    storage.corruptKey("limits", {0xDE, 0xAD, 0xBE, 0xEF});
    storage.corruptKey("basal", {0x01, 0x02});
    ASSERT_EQ(failingLedger.init(), 0);
    // Defaults remain intact
    EXPECT_FLOAT_EQ(failingLedger.getSafetyLimits().maxSingleBolusUnits, 15.0f);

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

    // Storage write failure rolls back active in-flight flag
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

    // Buffer too small returns -ENOSPC
    uint8_t tiny = 0U;
    EXPECT_EQ(nvs.read("k1", &tiny, sizeof(tiny), actualLen), -ENOSPC);

    // Delete and confirm ENOENT
    ASSERT_EQ(nvs.remove("k1"), 0);
    EXPECT_EQ(nvs.read("k1", &readBack, sizeof(readBack), actualLen), -ENOENT);

    // Invalid args
    EXPECT_EQ(nvs.write(nullptr, &value, sizeof(value)), -EINVAL);
    EXPECT_EQ(nvs.write("k1", nullptr, sizeof(value)), -EINVAL);
    EXPECT_EQ(nvs.write("k1", &value, 0U), -EINVAL);
    EXPECT_EQ(nvs.read(nullptr, &readBack, sizeof(readBack), actualLen), -EINVAL);
    EXPECT_EQ(nvs.remove(""), -EINVAL);
}
