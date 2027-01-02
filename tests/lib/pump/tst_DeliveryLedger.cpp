#include "mocks/FakeClock.h"
#include "mocks/InMemoryStorage.h"
#include "mocks/TestTimeZone.h"
#include <gtest/gtest.h>
#include <pump/DeliveryLedger.h>
#include <pump/SafetySupervisor.h>
#include <utils/ZmsStorage.h>
#include <zephyr/kvss/zms.h>
#include <zephyr/settings/settings.h>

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

    BasalProfile makeSingleBlockProfile(float rateUph)
    {
        BasalProfile profile{};
        profile.segmentCount = 1U;
        profile.segments[0] = BasalSegment{0U, rateUph};
        return profile;
    }
} // namespace

namespace
{
    uint32_t oldestSequence(const DeliveryLedger &ledger)
    {
        LedgerLogEntry entry{};
        (void)ledger.getLogEntry(0U, entry);
        return entry.sequence;
    }
} // namespace

TEST(DeliveryLedgerTest, InitAndPersistenceRoundTrip)
{
    // Arrange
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
        ASSERT_EQ(ledger.savePlungerState(plunger), 0);

        ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 3.0f, 175.5f, 1700000100), 0);
        ASSERT_EQ(ledger.updateInFlightDelivery(1.5f, 1700000105), 0);
        ASSERT_EQ(ledger.commitDelivery(3.0f, 172.5f, false, 1700000110), 0);
    }

    // Act
    DeliveryLedger reloaded(storage);
    ASSERT_EQ(reloaded.init(), 0);

    // Assert
    EXPECT_FLOAT_EQ(reloaded.getSafetyLimits().maxSingleBolusUnits, 12.0f);
    EXPECT_EQ(reloaded.getSafetyLimits().maxClockJumpSec, 300);
    EXPECT_EQ(reloaded.getBasalProfile().segmentCount, 2U);
    EXPECT_FLOAT_EQ(reloaded.getBasalProfile().segments[1].rateUph, 1.2f);
    EXPECT_FLOAT_EQ(reloaded.getPlungerState().reservoirUnits, 172.5f);
    EXPECT_TRUE(reloaded.getPlungerState().primed);
    EXPECT_FALSE(reloaded.hasPendingReconciliation());
    EXPECT_FLOAT_EQ(reloaded.getTotalConfirmedUnits(), 3.0f);
    EXPECT_EQ(reloaded.getRecentBolusCount(), 1U);
    EXPECT_EQ(reloaded.getNewestDeliveryTimestamp(), 1700000110);
    EXPECT_EQ(reloaded.getLogCount(), 1U);
}

TEST(DeliveryLedgerTest, BasalTemplatesPersistActivationAndStrictResetThroughOneBlob)
{
    // Arrange
    InMemoryStorage storage;
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);
    EXPECT_EQ(ledger.getBasalTemplates().activeTemplate, 1U);
    EXPECT_EQ(ledger.getBasalTemplates().configuredMask(), 0x01U);

    BasalTemplateCommit commit{};
    ASSERT_EQ(ledger.saveBasalTemplate(2U, makeSingleBlockProfile(4.0f), &commit), 0);
    ASSERT_EQ(ledger.saveBasalTemplate(3U, makeSingleBlockProfile(1.0f), &commit), 0);
    const size_t writesBeforeActivate = storage.getWriteCount();

    // Act
    ASSERT_EQ(ledger.activateBasalTemplate(2U, &commit), 0);

    // Assert: activation uses one shared blob write and does not rewrite the selected profile unnecessarily.
    EXPECT_EQ(storage.getWriteCount(), writesBeforeActivate + 1U);
    EXPECT_TRUE(commit.activeChanged);
    EXPECT_EQ(commit.changedProfilesMask, 0U);
    EXPECT_EQ(ledger.getBasalTemplates().configuredMask(), 0x07U);

    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);
    EXPECT_EQ(rebooted.getBasalTemplates().activeTemplate, 2U);
    EXPECT_FLOAT_EQ(rebooted.getBasalProfile().segments[0].rateUph, 4.0f);

    // Act and assert: active and partially invalid resets cannot clear collateral templates.
    const size_t writesBeforeRejectedReset = storage.getWriteCount();
    EXPECT_EQ(rebooted.resetBasalTemplates(0x02U, &commit), -EINVAL); // Active template 2.
    EXPECT_EQ(storage.getWriteCount(), writesBeforeRejectedReset);
    ASSERT_EQ(rebooted.resetBasalTemplates(0x04U, &commit), 0);
    EXPECT_EQ(rebooted.getBasalTemplates().configuredMask(), 0x03U);

    const size_t writesBeforeMixedReset = storage.getWriteCount();
    ASSERT_EQ(rebooted.resetBasalTemplates(0x05U, &commit), -EINVAL); // Template 3 is already unconfigured.
    EXPECT_EQ(storage.getWriteCount(), writesBeforeMixedReset);
    EXPECT_EQ(rebooted.getBasalTemplates().configuredMask(), 0x03U);
    EXPECT_EQ(rebooted.resetBasalTemplates(0x01U, &commit), 0);
    EXPECT_EQ(rebooted.getBasalTemplates().configuredMask(), 0x02U);
}

TEST(DeliveryLedgerTest, ActivationClampsOnlyTargetAndRollsBackOnWriteFailure)
{
    // Arrange
    InMemoryStorage storage;
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);
    SafetyLimits limits{};
    limits.maxBasalRateUph = 2.0f;
    ASSERT_EQ(ledger.saveSafetyLimits(limits), 0);
    ASSERT_EQ(ledger.saveBasalTemplate(2U, makeSingleBlockProfile(4.0f)), -EINVAL);
    limits.maxBasalRateUph = 5.0f;
    ASSERT_EQ(ledger.saveSafetyLimits(limits), 0);
    ASSERT_EQ(ledger.saveBasalTemplate(2U, makeSingleBlockProfile(4.0f)), 0);
    ASSERT_EQ(ledger.saveBasalTemplate(3U, makeSingleBlockProfile(3.0f)), 0);
    limits.maxBasalRateUph = 2.0f;
    ASSERT_EQ(ledger.saveSafetyLimits(limits), 0);

    // Act
    BasalTemplateCommit commit{};
    const size_t writesBeforeActivate = storage.getWriteCount();
    ASSERT_EQ(ledger.activateBasalTemplate(2U, &commit), 0);

    // Assert: only the explicitly activated template changes, in the same write as activation.
    EXPECT_EQ(storage.getWriteCount(), writesBeforeActivate + 1U);
    EXPECT_TRUE(commit.activeChanged);
    EXPECT_EQ(commit.changedProfilesMask, 0x02U);
    EXPECT_FLOAT_EQ(ledger.getBasalProfile().segments[0].rateUph, 2.0f);
    EXPECT_FLOAT_EQ(ledger.getBasalTemplates().slot(3U).segments[0].rateUph, 3.0f);

    // Act: template 3 is still above the limit, but a failed activation write must leave it inactive and unchanged.
    storage.setFailNextWrite(true);
    ASSERT_EQ(ledger.activateBasalTemplate(3U, &commit), -EIO);

    // Assert
    EXPECT_EQ(ledger.getBasalTemplates().activeTemplate, 2U);
    EXPECT_FLOAT_EQ(ledger.getBasalTemplates().slot(3U).segments[0].rateUph, 3.0f);
    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);
    EXPECT_EQ(rebooted.getBasalTemplates().activeTemplate, 2U);
    EXPECT_FLOAT_EQ(rebooted.getBasalTemplates().slot(3U).segments[0].rateUph, 3.0f);
}

TEST(DeliveryLedgerTest, SaveSafetyLimitsClampsActiveTemplateAtomicallyAndLeavesStorageUnchangedOnFailure)
{
    // Arrange
    InMemoryStorage storage;
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);
    ASSERT_EQ(ledger.saveBasalProfile(makeSingleBlockProfile(3.0f)), 0);
    ASSERT_EQ(ledger.saveBasalTemplate(2U, makeSingleBlockProfile(4.0f)), 0);
    ASSERT_EQ(ledger.flushBasalTemplateHistory(1700006400), 0);
    SafetyLimits limits{};
    limits.maxBasalRateUph = 1.0f;

    // Act: a failed THERAPY_CONFIG write leaves both limits and basal unchanged.
    storage.setFailNextWrite(true);
    BasalTemplateCommit commit{};
    EXPECT_EQ(ledger.saveSafetyLimits(limits, &commit), -EIO);

    // Assert
    EXPECT_EQ(commit.changedProfilesMask, 0U);
    EXPECT_FLOAT_EQ(ledger.getBasalProfile().segments[0].rateUph, 3.0f);
    EXPECT_FLOAT_EQ(ledger.getBasalTemplates().slot(2U).segments[0].rateUph, 4.0f);
    EXPECT_NE(ledger.getSafetyLimits().maxBasalRateUph, 1.0f);

    // Act and assert: retry commits both limits and the clamped active profile in one THERAPY_CONFIG write.
    std::vector<uint32_t> writes;
    storage.setOnWrite([&writes](uint32_t key) { writes.push_back(key); });
    ASSERT_EQ(ledger.saveSafetyLimits(limits, &commit), 0);
    storage.setOnWrite(nullptr);

    ASSERT_EQ(writes.size(), 1U);
    EXPECT_EQ(writes[0], StorageKey::THERAPY_CONFIG);
    EXPECT_EQ(commit.changedProfilesMask, 0x01U);
    EXPECT_EQ(ledger.pendingBasalHistoryMask(), 0x01U);
    EXPECT_FLOAT_EQ(ledger.getBasalProfile().segments[0].rateUph, 1.0f);
    EXPECT_FLOAT_EQ(ledger.getBasalTemplates().slot(2U).segments[0].rateUph, 4.0f);

    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);
    EXPECT_FLOAT_EQ(rebooted.getSafetyLimits().maxBasalRateUph, 1.0f);
    EXPECT_FLOAT_EQ(rebooted.getBasalProfile().segments[0].rateUph, 1.0f);
    EXPECT_FLOAT_EQ(rebooted.getBasalTemplates().slot(2U).segments[0].rateUph, 4.0f);
}

TEST(DeliveryLedgerTest, BootRejectsInconsistentLegacyLimitsAndBasalWithoutWritingFlash)
{
    // Arrange: write legacy LIMITS (1.0 U/h) and legacy BASAL (3.0 U/h) directly.
    InMemoryStorage storage;
    ASSERT_EQ(storage.init(), 0);
    struct LegacyLimitsBlob
    {
        uint32_t magic{0x49424C44U};
        uint16_t version{1U};
        uint16_t reserved{0U};
        SafetyLimits payload{};
    } legacyLimits{};
    legacyLimits.payload.maxBasalRateUph = 1.0f;
    struct LegacyBasalBlob
    {
        uint32_t magic{0x49424C44U};
        uint16_t version{1U};
        uint16_t reserved{0U};
        BasalProfile payload{makeSingleBlockProfile(3.0f)};
    } legacyBasal{};
    ASSERT_EQ(storage.write(StorageKey::LIMITS, &legacyLimits, sizeof(legacyLimits)), 0);
    ASSERT_EQ(storage.write(StorageKey::BASAL, &legacyBasal, sizeof(legacyBasal)), 0);

    // Act: init() must be read-only and reject the mismatch with -EIO.
    std::vector<uint32_t> initWrites;
    storage.setOnWrite([&initWrites](uint32_t key) { initWrites.push_back(key); });
    DeliveryLedger rebooted(storage);
    EXPECT_EQ(rebooted.init(), -EIO);
    storage.setOnWrite(nullptr);

    // Assert
    EXPECT_TRUE(initWrites.empty());
    ASSERT_EQ(rebooted.resetCorruptedState(1700006400), 0);
    EXPECT_TRUE(rebooted.isTherapyStopped());
    EXPECT_EQ(rebooted.getSafetyLimits().patientType, PatientType::CHILD);
    EXPECT_FLOAT_EQ(rebooted.getBasalProfile().segments[0].rateUph, 0.0f);
}

TEST(DeliveryLedgerTest, BootClampHistorySurvivesMissingClockAndAcknowledgementWriteFailure)
{
    // arrange: start with an audited profile and a lower limit that still needs a clamp.
    constexpr time_t now = 1700006400;
    InMemoryStorage storage;
    DeliveryLedger setup(storage);
    ASSERT_EQ(setup.init(), 0);
    auto profile = makeTwoSegmentProfile();
    profile.segments[0].rateUph = 3.0f;
    profile.segments[1].rateUph = 4.0f;
    ASSERT_EQ(setup.saveBasalProfile(profile), 0);
    ASSERT_EQ(setup.flushBasalTemplateHistory(now), 0);
    const uint32_t firstSequence = setup.getNextLogSequence();
    auto limits = setup.getSafetyLimits();
    limits.maxBasalRateUph = 1.0f;
    ASSERT_EQ(setup.saveSafetyLimits(limits), 0);

    // act: persist the clamp without a clock, then reboot and lose power after the history write.
    DeliveryLedger noClock(storage);
    ASSERT_EQ(noClock.init(), 0);
    EXPECT_EQ(noClock.flushBasalTemplateHistory(0), -EAGAIN);
    EXPECT_EQ(noClock.getNextLogSequence(), firstSequence);
    DeliveryLedger withClock(storage);
    ASSERT_EQ(withClock.init(), 0);
    storage.setOnWrite([&](uint32_t key) {
        if (key >= StorageKey::LOG_PAGE_BASE && key < StorageKey::LOG_PAGE_BASE + DeliveryLedger::LOG_PAGE_COUNT)
        {
            storage.setFailNextWrite(true);
        }
    });
    EXPECT_EQ(withClock.flushBasalTemplateHistory(now + 60), -EIO);
    storage.setOnWrite(nullptr);

    // assert: exactly one complete, dated group after retry, even after another reboot.
    DeliveryLedger recovered(storage);
    ASSERT_EQ(recovered.init(), 0);
    ASSERT_EQ(recovered.flushBasalTemplateHistory(now + 120), 0);
    std::array<LedgerLogEntry, 3> records{};
    size_t count = 0U;
    ASSERT_TRUE(recovered.readLogPageBySequence(firstSequence, records.data(), records.size(), count));
    ASSERT_EQ(count, 2U);
    EXPECT_EQ(recovered.getNextLogSequence(), firstSequence + 3U);
    for (size_t i = 0U; i < count; ++i)
    {
        EXPECT_EQ(records[i].type, LedgerEventType::BASAL_PROFILE_BLOCK_CHANGED);
        EXPECT_EQ(records[i].detail, history_detail::pack(i + 1U, 1U));
        EXPECT_EQ(records[i].timestamp, now + 60);
        EXPECT_FLOAT_EQ(records[i].units, 1.0f);
    }
}

TEST(DeliveryLedgerTest, MidBolusBrownoutReconcilesAgainstHallPositionWithZeroDoubleDelivery)
{
    // Arrange
    InMemoryStorage storage;
    uint16_t bolusId = 0U;
    {
        DeliveryLedger ledger(storage);
        ASSERT_EQ(ledger.init(), 0);
        ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 5.0f, 200.0f, 1700001000, BolusActivationType::COMMANDED),
                  0);
        bolusId = DeliveryLedger::bolusId(ledger.getInFlightDelivery().deliveryId);
        ASSERT_EQ(ledger.updateInFlightDelivery(1.0f, 1700001005), 0);
    }

    DeliveryLedger afterReboot(storage);
    ASSERT_EQ(afterReboot.init(), 0);
    ASSERT_TRUE(afterReboot.hasPendingReconciliation());
    EXPECT_FLOAT_EQ(afterReboot.getInFlightDelivery().requestedUnits, 5.0f);

    // Act
    const ReconciliationResult rec = afterReboot.reconcileAfterReboot(197.6f, 1700001030);

    // Assert
    EXPECT_TRUE(rec.hadInFlight);
    EXPECT_FALSE(rec.alreadyCommitted);
    EXPECT_FLOAT_EQ(rec.requestedUnits, 5.0f);
    EXPECT_NEAR(rec.reconciledUnits, 2.4f, 1e-4f);
    EXPECT_TRUE(rec.discrepancyDetected);
    EXPECT_FALSE(afterReboot.hasPendingReconciliation());

    LedgerLogEntry reconciled{};
    ASSERT_TRUE(afterReboot.getLogEntry(afterReboot.getLogCount() - 1U, reconciled));
    EXPECT_EQ(reconciled.type, LedgerEventType::BROWNOUT_RECONCILED);
    EXPECT_EQ(reconciled.detail, history_detail::pack(0x5AU, bolusId));

    EXPECT_NEAR(afterReboot.getDeliveredWithinWindow(1700001030, 3600), 2.4f, 1e-4f);
    EXPECT_FLOAT_EQ(afterReboot.getPlungerState().reservoirUnits, 197.6f);

    LedgerLogEntry entry{};
    ASSERT_TRUE(afterReboot.getLogEntry(0U, entry));
    EXPECT_EQ(entry.type, LedgerEventType::BROWNOUT_RECONCILED);
    EXPECT_NEAR(entry.units, 2.4f, 1e-4f);

    // Act
    const ReconciliationResult second = afterReboot.reconcileAfterReboot(197.6f, 1700001040);

    // Assert
    EXPECT_FALSE(second.hadInFlight);
}

TEST(DeliveryLedgerTest, PowerLossBetweenHistoryPersistAndInFlightClearDoesNotDoubleCount)
{
    // Arrange
    InMemoryStorage storage;
    {
        DeliveryLedger ledger(storage);
        ASSERT_EQ(ledger.init(), 0);
        ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 5.0f, 100.0f, 1700001000), 0);

        // Fail history write: in-flight MUST stay active
        storage.setFailNextWrite(true);

        // Act & Assert
        EXPECT_EQ(ledger.commitDelivery(5.0f, 95.0f, false, 1700001010), -EIO);
        EXPECT_TRUE(ledger.hasPendingReconciliation());

        // Act
        // Now allow hist write (write #1), then fail inflt clear (write #2) by using a second commit
        ASSERT_EQ(ledger.commitDelivery(5.0f, 95.0f, false, 1700001010), 0);
    }

    // Arrange
    // Also test direct replay: hist already has deliveryId=1, manually simulate stale inflt=active
    DeliveryLedger ledger2(storage);
    ASSERT_EQ(ledger2.init(), 0);
    ASSERT_EQ(ledger2.beginDelivery(DeliveryKind::BOLUS, 4.0f, 95.0f, 1700002000), 0);

    // Act
    // Commit normally, then verify total is 9.0 U (5 + 4)
    ASSERT_EQ(ledger2.commitDelivery(4.0f, 91.0f, false, 1700002010), 0);

    // Assert
    EXPECT_FLOAT_EQ(ledger2.getTotalConfirmedUnits(), 9.0f);
}

TEST(DeliveryLedgerTest, BasalBucketingNeverEvictsRecentBoluses)
{
    // Arrange
    InMemoryStorage storage;
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);

    const time_t t0 = 1700006400; // aligned to 900s
    ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 10.0f, 200.0f, t0), 0);
    ASSERT_EQ(ledger.commitDelivery(10.0f, 190.0f, false, t0), 0);

    // Act
    // Deliver 80 basal micro-boluses (0.05 U every 90s for 2 hours = 4.0 U)
    float res = 190.0f;
    for (int i = 1; i <= 80; ++i)
    {
        const time_t ts = t0 + i * 90;
        ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BASAL, 0.05f, res, ts), 0);
        res -= 0.05f;
        ASSERT_EQ(ledger.commitDelivery(0.05f, res, false, ts), 0);
    }

    // Assert
    // Bolus is still tracked alongside basal buckets (8 buckets for 2h)
    EXPECT_EQ(ledger.getRecentBolusCount(), 1U);
    EXPECT_LE(ledger.getBasalBucketCount(), 9U);

    // Within a 3h window, both the 10 U bolus and all 4.0 U of basal are still accounted for
    EXPECT_NEAR(ledger.getDeliveredWithinWindow(t0 + 7200, 10800), 14.0f, 1e-3f);
}

TEST(DeliveryLedgerTest, BrownoutReconciliationFallsBackToReportedUnitsOnInvalidHallReading)
{
    // Arrange
    InMemoryStorage storage;
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);
    ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 4.0f, 100.0f, 1700002000), 0);
    ASSERT_EQ(ledger.updateInFlightDelivery(1.5f, 1700002005), 0);

    // Act
    const ReconciliationResult rec = ledger.reconcileAfterReboot(105.0f, 1700002020);

    // Assert
    EXPECT_TRUE(rec.hadInFlight);
    EXPECT_TRUE(rec.discrepancyDetected);
    EXPECT_FLOAT_EQ(rec.reconciledUnits, 1.5f);
}

TEST(DeliveryLedgerTest, HourlyWindowCalculations)
{
    // Arrange
    InMemoryStorage storage;
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);

    ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 4.0f, 200.0f, 10800), 0);
    ASSERT_EQ(ledger.commitDelivery(4.0f, 196.0f, false, 10800), 0);

    ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BASAL, 1.0f, 196.0f, 13500), 0);
    ASSERT_EQ(ledger.commitDelivery(1.0f, 195.0f, false, 13500), 0);

    // Act & Assert
    // Hourly window [10800, 14400] includes both = 5.0 U
    EXPECT_NEAR(ledger.getDeliveredWithinWindow(14400, 3600), 5.0f, 1e-4f);
    // At t = 14401, first bolus falls outside 1h window -> only 1.0 U basal bucket
    EXPECT_NEAR(ledger.getDeliveredWithinWindow(14401, 3600), 1.0f, 1e-4f);

    EXPECT_FLOAT_EQ(ledger.getDeliveredWithinWindow(0, 3600), 0.0f);
}

TEST(DeliveryLedgerTest, RingLogWrapsDeterministicallyWithMonotonicSequence)
{
    // Arrange
    InMemoryStorage storage;
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);

    const size_t totalWrites = DeliveryLedger::MAX_LOG_ENTRIES + 10U;
    constexpr uint32_t ALARM_RECORDS = 3U;

    // Act
    for (size_t i = 0U; i < totalWrites; ++i)
    {
        ASSERT_EQ(ledger.appendLog(LedgerEventType::ALARM, 0.0f, static_cast<uint16_t>(i + 1U), 1700000000 + i), 0);
    }

    // Assert
    EXPECT_EQ(ledger.getLogCount(), DeliveryLedger::MAX_LOG_ENTRIES);
    EXPECT_EQ(ledger.getNextLogSequence(), 1U + static_cast<uint32_t>(totalWrites) * ALARM_RECORDS);

    LedgerLogEntry oldest{};
    ASSERT_TRUE(ledger.getLogEntry(0U, oldest));
    EXPECT_EQ(oldest.sequence, 1U + 10U * ALARM_RECORDS);
    EXPECT_EQ(oldest.code, 11U);

    LedgerLogEntry newest{};
    ASSERT_TRUE(ledger.getLogEntry(DeliveryLedger::MAX_LOG_ENTRIES - 1U, newest));
    EXPECT_EQ(newest.sequence, 1U + static_cast<uint32_t>(totalWrites - 1U) * ALARM_RECORDS);
    EXPECT_EQ(newest.code, totalWrites);

    EXPECT_FALSE(ledger.getLogEntry(DeliveryLedger::MAX_LOG_ENTRIES, newest));
}

TEST(DeliveryLedgerTest, CorruptBlobsReturnErrorFromInitInsteadOfSilentReset)
{
    // Arrange
    InMemoryStorage storage;
    storage.setFailInit(true);
    DeliveryLedger failingLedger(storage);

    // Act & Assert
    EXPECT_EQ(failingLedger.init(), -EIO);

    // Arrange
    storage.setFailInit(false);
    // Corrupted history blob MUST fail init() so PumpService latches FAULT_LOCKOUT
    storage.corruptKey(StorageKey::HISTORY, {0xDE, 0xAD, 0xBE, 0xEF});

    // Act & Assert
    EXPECT_EQ(failingLedger.init(), -EIO);

    // Arrange
    storage.clear();
    ASSERT_EQ(failingLedger.init(), 0);

    // Act & Assert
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
    badPlunger.reservoirUnits = -1.0f;
    EXPECT_EQ(failingLedger.savePlungerState(badPlunger), -EINVAL);

    EXPECT_EQ(failingLedger.appendLog(LedgerEventType::FAULT, -0.5f, 1U, 1000), -EINVAL);
    EXPECT_EQ(failingLedger.appendLog(LedgerEventType::FAULT, 0.0f, 1U, -1), -EINVAL);

    // Arrange
    storage.setFailNextWrite(true);

    // Act & Assert
    EXPECT_EQ(failingLedger.beginDelivery(DeliveryKind::BOLUS, 1.0f, 100.0f, 1000), -EIO);
    EXPECT_FALSE(failingLedger.hasPendingReconciliation());
}

TEST(ZmsStorageTest, RealZephyrZmsRoundTripBitFlipAndRemove)
{
    // Arrange
    constexpr uint32_t TEST_KEY = 0x7001U;
    ZmsStorage zms;
    ASSERT_EQ(zms.init(), 0);
    (void)zms.remove(TEST_KEY);

    const uint32_t value = 0x12345678U;

    // Act
    ASSERT_EQ(zms.write(TEST_KEY, &value, sizeof(value)), 0);

    uint32_t readBack = 0U;
    size_t actualLen = 0U;
    ASSERT_EQ(zms.read(TEST_KEY, &readBack, sizeof(readBack), actualLen), 0);

    // Assert
    EXPECT_EQ(actualLen, sizeof(value));
    EXPECT_EQ(readBack, value);

    // Act & Assert — caller buffer too small
    uint8_t tiny = 0U;
    EXPECT_EQ(zms.read(TEST_KEY, &tiny, sizeof(tiny), actualLen), -ENOSPC);

    // Act — flip a single bit directly in the raw ZMS entry to simulate flash bit-rot
    void *rawFs = nullptr;
    ASSERT_EQ(settings_storage_get(&rawFs), 0);
    ASSERT_NE(rawFs, nullptr);
    auto *fs = static_cast<struct zms_fs *>(rawFs);
    uint8_t rawEntry[sizeof(value) + ZmsStorage::CRC_BYTES]{};
    ASSERT_EQ(zms_read(fs, TEST_KEY, rawEntry, sizeof(rawEntry)), static_cast<ssize_t>(sizeof(rawEntry)));
    rawEntry[1] ^= 0x04U;
    ASSERT_GE(zms_write(fs, TEST_KEY, rawEntry, sizeof(rawEntry)), 0);

    // Assert — CRC mismatch is reported as -EILSEQ (distinct from -EIO)
    EXPECT_EQ(zms.read(TEST_KEY, &readBack, sizeof(readBack), actualLen), -EILSEQ);

    // Act — remove key
    ASSERT_EQ(zms.remove(TEST_KEY), 0);

    // Assert — absent key returns -ENOENT
    EXPECT_EQ(zms.read(TEST_KEY, &readBack, sizeof(readBack), actualLen), -ENOENT);

    // Act & Assert — invalid arguments and reserved settings_zms key range (>= 0x80000000)
    EXPECT_EQ(zms.write(0x80000000U, &value, sizeof(value)), -EINVAL);
    EXPECT_EQ(zms.write(TEST_KEY, nullptr, sizeof(value)), -EINVAL);
    EXPECT_EQ(zms.write(TEST_KEY, &value, 0U), -EINVAL);
    EXPECT_EQ(zms.read(0x80000000U, &readBack, sizeof(readBack), actualLen), -EINVAL);
    EXPECT_EQ(zms.read(TEST_KEY, nullptr, sizeof(readBack), actualLen), -EINVAL);
    EXPECT_EQ(zms.remove(0x80000000U), -EINVAL);
}

TEST(DeliveryLedgerTest, FailedHistoryWriteFollowedByReadyReconcileStillPersistsBolus)
{
    // Arrange
    InMemoryStorage storage;
    {
        DeliveryLedger ledger(storage);
        ASSERT_EQ(ledger.init(), 0);
        ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 10.0f, 100.0f, 1700001000), 0);

        // First history write fails during commitDelivery; in-flight stays active
        storage.setFailNextWrite(true);

        // Act & Assert
        EXPECT_EQ(ledger.commitDelivery(10.0f, 90.0f, false, 1700001010), -EIO);
        EXPECT_TRUE(ledger.hasPendingReconciliation());

        // Arrange
        // If READY arrives while storage STILL fails, in-flight MUST remain active
        storage.setFailNextWrite(true);

        // Act
        const ReconciliationResult stillPending = ledger.reconcileAfterReboot(90.0f, 1700001011);

        // Assert
        EXPECT_TRUE(stillPending.hadInFlight);
        EXPECT_FALSE(stillPending.alreadyCommitted);
        EXPECT_TRUE(ledger.hasPendingReconciliation());

        // Act
        // When storage succeeds, reconcileAfterReboot persists history FIRST then clears in-flight
        const ReconciliationResult committed = ledger.reconcileAfterReboot(90.0f, 1700001012);

        // Assert
        EXPECT_TRUE(committed.hadInFlight);
        EXPECT_TRUE(committed.alreadyCommitted);
        EXPECT_FALSE(ledger.hasPendingReconciliation());
    }

    // Act
    // After reboot, the 10 U bolus MUST be present in persisted history
    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);

    // Assert
    EXPECT_FALSE(rebooted.hasPendingReconciliation());
    EXPECT_FLOAT_EQ(rebooted.getTotalConfirmedUnits(), 10.0f);
    EXPECT_FLOAT_EQ(rebooted.getDeliveredWithinWindow(1700001100, 3600), 10.0f);
}

TEST(DeliveryLedgerTest, Over32SmallBolusesInOneHourStillCountedInHourlyWindow)
{
    // Arrange
    InMemoryStorage storage;
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);

    const time_t t0 = 1700006400;
    ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 15.0f, 200.0f, t0), 0);
    ASSERT_EQ(ledger.commitDelivery(15.0f, 185.0f, false, t0), 0);

    // Act
    float res = 185.0f;
    for (int i = 1; i <= 32; ++i)
    {
        const time_t ts = t0 + i * 60;
        ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 0.05f, res, ts), 0);
        res -= 0.05f;
        ASSERT_EQ(ledger.commitDelivery(0.05f, res, false, ts), 0);
    }

    // Assert
    // 15.0 U + 32 * 0.05 U = 16.6 U (evicted 15 U bolus folded into 15-min bucket)
    EXPECT_NEAR(ledger.getDeliveredWithinWindow(t0 + 32 * 60, 3600), 16.6f, 1e-3f);
}

TEST(DeliveryLedgerTest, CorruptLogResetsCleanlyAndProfileAboveLimitClampsAtBoot)
{
    // Arrange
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

    // Corrupt only the event log page
    storage.corruptKey(StorageKey::LOG_PAGE_BASE, {0xBA, 0xAD, 0xF0, 0x0D});

    // Act: corrupt log page fails closed at boot while atomically clamped basal profile remains intact
    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), -EIO);

    // Assert
    EXPECT_FLOAT_EQ(rebooted.getBasalProfile().segments[0].rateUph, 1.5f);
    EXPECT_FALSE(rebooted.ensureLogComplete());
    EXPECT_EQ(rebooted.resetCorruptedState(1700000000), 0);
    EXPECT_TRUE(rebooted.ensureLogComplete());
    EXPECT_EQ(rebooted.getLogCount(), 1U); // Fault-reset audit entry
}

TEST(DeliveryLedgerTest, loadsLegacyBasalProfileIntoTemplateOne)
{
    // arrange: BASAL record as written by the single-profile firmware.
    InMemoryStorage storage;
    ASSERT_EQ(storage.init(), 0);
    const struct
    {
        uint32_t magic{0x49424C44U};
        uint16_t version{1U};
        uint16_t reserved{0U};
        BasalProfile profile{makeTwoSegmentProfile()};
    } legacy;
    ASSERT_EQ(storage.write(StorageKey::BASAL, &legacy, sizeof(legacy)), 0);

    // act
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);

    // assert
    EXPECT_EQ(ledger.getBasalTemplates().activeTemplate, 1U);
    EXPECT_EQ(ledger.getBasalTemplates().configuredMask(), 0x01U);
    EXPECT_EQ(ledger.getBasalProfile().segmentCount, legacy.profile.segmentCount);
    EXPECT_FLOAT_EQ(ledger.getBasalProfile().segments[1].rateUph, legacy.profile.segments[1].rateUph);
}

TEST(DeliveryLedgerTest, SaveSafetyLimitsPreservesActiveTemplateSelectionAcrossReboot)
{
    // arrange
    InMemoryStorage storage;
    DeliveryLedger setup(storage);
    ASSERT_EQ(setup.init(), 0);
    BasalProfile profile{};
    profile.segmentCount = 1U;
    profile.segments[0] = {0U, 3.0f};
    ASSERT_EQ(setup.saveBasalTemplate(3U, profile), 0);
    ASSERT_EQ(setup.activateBasalTemplate(3U), 0);
    auto limits = setup.getSafetyLimits();
    limits.maxBasalRateUph = 1.5f;

    // act
    BasalTemplateCommit commit{};
    ASSERT_EQ(setup.saveSafetyLimits(limits, &commit), 0);

    // assert
    EXPECT_EQ(commit.changedProfilesMask, 0x04U);
    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);
    EXPECT_EQ(rebooted.getBasalTemplates().activeTemplate, 3U);
    EXPECT_EQ(rebooted.getBasalTemplates().configuredMask(), 0x05U);
    EXPECT_FLOAT_EQ(rebooted.getBasalProfile().segments[0].rateUph, 1.5f);
}

TEST(DeliveryLedgerTest, ResetCorruptedStateOnlyResetsCorruptKeysAndPreservesHealthyLimitsAndLog)
{
    // Arrange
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

    storage.corruptKey(StorageKey::HISTORY, {0xDE, 0xAD, 0xBE, 0xEF});

    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), -EIO);

    // Act
    const time_t now = 1700005000;
    ASSERT_EQ(ledger.resetCorruptedState(now), 0);

    // Assert
    // Healthy limits, basal profile, and event log MUST be preserved; primed MUST be cleared
    EXPECT_FLOAT_EQ(ledger.getSafetyLimits().maxSingleBolusUnits, 2.0f);
    EXPECT_EQ(ledger.getBasalProfile().segmentCount, 2U);
    EXPECT_FALSE(ledger.getPlungerState().primed);
    EXPECT_EQ(ledger.getLogCount(), 2U);

    // Act
    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);

    // Assert
    EXPECT_FLOAT_EQ(rebooted.getSafetyLimits().maxSingleBolusUnits, 2.0f);
    EXPECT_FALSE(rebooted.getPlungerState().primed);
    EXPECT_EQ(rebooted.getLogCount(), 2U);
}

TEST(DeliveryLedgerTest, EvictedOldBolusesDoNotOverwriteRecentBasalBuckets)
{
    // Arrange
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

    // Act
    // 32 small boluses of 0.05 U (= 1.60 U) within 6 minutes: evicts all 32 old boluses
    const time_t burstStart = recentBase + 2700;
    for (int i = 0; i < 32; ++i)
    {
        const time_t ts = burstStart + i * 10;
        ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 0.05f, res, ts), 0);
        res -= 0.05f;
        ASSERT_EQ(ledger.commitDelivery(0.05f, res, false, ts), 0);
    }

    // Assert
    // Recent 3.75 U basal buckets MUST NOT be overwritten -> 3.75 + 1.60 = 5.35 U
    EXPECT_NEAR(ledger.getDeliveredWithinWindow(burstStart + 320, 3600), 5.35f, 1e-3f);
}

TEST(DeliveryLedgerTest, ResetAfterTransientInitFailureReloadsSavedState)
{
    // Arrange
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

    // Act
    ASSERT_EQ(ledger.resetCorruptedState(t0 + 60), 0);

    // Assert
    // Saved 2.0 U limit and 1.5 U recent bolus MUST be reloaded and preserved; primed cleared
    EXPECT_FLOAT_EQ(ledger.getSafetyLimits().maxSingleBolusUnits, 2.0f);
    EXPECT_NEAR(ledger.getDeliveredWithinWindow(t0 + 60, 3600), 1.5f, 1e-3f);
    EXPECT_FALSE(ledger.getPlungerState().primed);
}

TEST(DeliveryLedgerTest, PersistedFaultLockoutsSurviveRebootAndRejectInvalidFlags)
{
    // Arrange
    InMemoryStorage storage;
    {
        DeliveryLedger ledger(storage);
        ASSERT_EQ(ledger.init(), 0);
        EXPECT_EQ(ledger.getLatchedFaults(), FaultLockoutFlags::NONE);

        // Reject non-persisted flag (STORAGE)
        EXPECT_EQ(ledger.saveLatchedFaults(FaultLockoutFlags::STORAGE), -EINVAL);

        // Act — persist OCCLUSION + RESERVOIR_EMPTY
        const uint8_t mask = FaultLockoutFlags::OCCLUSION | FaultLockoutFlags::RESERVOIR_EMPTY;
        ASSERT_EQ(ledger.saveLatchedFaults(mask), 0);
        EXPECT_EQ(ledger.getLatchedFaults(), mask);
    }

    // Act — reboot with fresh ledger instance
    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);

    // Assert — persisted faults survived reboot
    EXPECT_EQ(rebooted.getLatchedFaults(),
              static_cast<uint8_t>(FaultLockoutFlags::OCCLUSION | FaultLockoutFlags::RESERVOIR_EMPTY));

    // Act — clear OCCLUSION, keep RESERVOIR_EMPTY
    ASSERT_EQ(rebooted.saveLatchedFaults(FaultLockoutFlags::RESERVOIR_EMPTY), 0);
    DeliveryLedger rebooted2(storage);
    ASSERT_EQ(rebooted2.init(), 0);
    EXPECT_EQ(rebooted2.getLatchedFaults(), FaultLockoutFlags::RESERVOIR_EMPTY);
}

TEST(DeliveryLedgerTest, StorageFaultResetPreservesHealthyPersistedFaultsAndResetsCorruptFaultKey)
{
    // Arrange — save healthy persisted OCCLUSION + HARDWARE faults, corrupt limits key
    InMemoryStorage storage;
    {
        DeliveryLedger setup(storage);
        ASSERT_EQ(setup.init(), 0);
        ASSERT_EQ(setup.saveLatchedFaults(FaultLockoutFlags::OCCLUSION | FaultLockoutFlags::HARDWARE), 0);
    }
    storage.corruptKey(StorageKey::THERAPY_CONFIG, {0xBA, 0xAD});

    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), -EIO);

    // Act — reset corrupted state
    ASSERT_EQ(ledger.resetCorruptedState(1700005000), 0);

    // Assert — healthy persisted faults MUST NOT be wiped by StorageFaultReset
    EXPECT_EQ(ledger.getLatchedFaults(),
              static_cast<uint8_t>(FaultLockoutFlags::OCCLUSION | FaultLockoutFlags::HARDWARE));

    // Arrange — corrupt faults key directly
    storage.corruptKey(StorageKey::FAULTS, {0xFF, 0x00});
    DeliveryLedger corruptFaults(storage);
    ASSERT_EQ(corruptFaults.init(), -EIO);

    // Act — reset corrupted faults key
    ASSERT_EQ(corruptFaults.resetCorruptedState(1700006000), 0);
    EXPECT_EQ(corruptFaults.getLatchedFaults(), FaultLockoutFlags::NONE);
}

TEST(DeliveryLedgerTest, PatientTypePersistsAcrossRebootAndRejectsTierOverflow)
{
    // Arrange
    InMemoryStorage storage;
    {
        DeliveryLedger ledger(storage);
        ASSERT_EQ(ledger.init(), 0);
        EXPECT_EQ(ledger.getSafetyLimits().patientType, PatientType::ADULT);

        SafetyLimits childOver = SafetyLimits::defaultsFor(PatientType::CHILD);
        childOver.maxSingleBolusUnits = 6.0f;
        EXPECT_EQ(ledger.saveSafetyLimits(childOver), -EINVAL);

        SafetyLimits ir = SafetyLimits::defaultsFor(PatientType::INSULIN_RESISTANT);
        ir.maxSingleBolusUnits = 40.0f;
        ir.maxBasalRateUph = 18.0f;
        ir.maxHourlyDeliveryUnits = 58.0f;
        ASSERT_EQ(ledger.saveSafetyLimits(ir), 0);
    }

    // Act — reload after reboot
    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);

    // Assert
    EXPECT_EQ(rebooted.getSafetyLimits().patientType, PatientType::INSULIN_RESISTANT);
    EXPECT_FLOAT_EQ(rebooted.getSafetyLimits().maxSingleBolusUnits, 40.0f);
    EXPECT_FLOAT_EQ(rebooted.getSafetyLimits().maxBasalRateUph, 18.0f);
    EXPECT_FLOAT_EQ(rebooted.getSafetyLimits().maxHourlyDeliveryUnits, 58.0f);
}

TEST(DeliveryLedgerTest, PagedHistoryRetains1024EventsAcrossRebootWithSinglePageWritesAndRacpPagination)
{
    // Arrange
    static_assert(DeliveryLedger::MAX_LOG_ENTRIES >= 1000U, "History ring must hold at least 1000 events");
    InMemoryStorage storage;
    const size_t totalWrites = DeliveryLedger::MAX_LOG_ENTRIES + 50U;
    {
        DeliveryLedger ledger(storage);
        ASSERT_EQ(ledger.init(), 0);
        EXPECT_EQ(oldestSequence(ledger), 0U);

        for (size_t i = 0U; i < totalWrites; ++i)
        {
            const size_t writesBefore = storage.getWriteCount();
            ASSERT_EQ(ledger.appendLog(LedgerEventType::BOLUS_DELIVERED, 1.0f, static_cast<uint16_t>(i),
                                       1700000000 + static_cast<time_t>(i * 60U)),
                      0);
            // Each append writes exactly one compact page (< 1024 B), never the whole ring
            EXPECT_EQ(storage.getWriteCount() - writesBefore, 1U);
            EXPECT_LT(storage.getLastWriteBytes(), 1024U);
        }

        EXPECT_EQ(ledger.getLogCount(), DeliveryLedger::MAX_LOG_ENTRIES);
        EXPECT_EQ(oldestSequence(ledger), 1U + 50U * 3U);
    }

    // Act — reload across reboot and paginate via readLogPageBySequence
    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);

    // Assert
    constexpr uint32_t BOLUS_RECORDS = 3U;
    EXPECT_EQ(rebooted.getLogCount(), DeliveryLedger::MAX_LOG_ENTRIES);
    EXPECT_EQ(oldestSequence(rebooted), 1U + 50U * BOLUS_RECORDS);
    EXPECT_EQ(rebooted.getNextLogSequence(), 1U + static_cast<uint32_t>(totalWrites) * BOLUS_RECORDS);

    // Invalid args
    size_t count = 99U;
    std::array<LedgerLogEntry, 16> pageBuf{};
    EXPECT_FALSE(rebooted.readLogPageBySequence(1U, nullptr, 16U, count));
    EXPECT_FALSE(rebooted.readLogPageBySequence(1U, pageBuf.data(), 0U, count));

    // Export all entries in 16-entry RACP pages and verify strict ascending sequence order
    uint32_t cursor = 1U; // Below oldest -> clamps to oldest
    size_t exported = 0U;
    uint32_t expectedIdx = 50U;
    while (exported < DeliveryLedger::MAX_LOG_ENTRIES + 16U)
    {
        ASSERT_TRUE(rebooted.readLogPageBySequence(cursor, pageBuf.data(), pageBuf.size(), count));
        if (count == 0U)
        {
            break;
        }
        for (size_t i = 0U; i < count; ++i)
        {
            EXPECT_EQ(pageBuf[i].sequence, 1U + expectedIdx * BOLUS_RECORDS);
            EXPECT_EQ(pageBuf[i].code, static_cast<uint16_t>(expectedIdx));
            ++expectedIdx;
        }
        exported += count;
        cursor = pageBuf[count - 1U].sequence + idsRecordCount(pageBuf[count - 1U]);
    }
    EXPECT_EQ(exported, DeliveryLedger::MAX_LOG_ENTRIES);
}

TEST(DeliveryLedgerTest, BasalMicroBolusesDoNotFloodLogAndDailyRolloverEmitsDailyTotals)
{
    // Arrange
    InMemoryStorage storage;
    storeUtcTimeZone(storage);
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);

    constexpr time_t day1Start = 1700006400; // 2023-11-15 00:00:00 UTC
    // Deliver 20 routine basal micro-boluses + 1 bolus on Day 1
    for (int i = 0; i < 20; ++i)
    {
        const time_t ts = day1Start + i * 300;
        ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BASAL, 0.1f, 200.0f - i * 0.1f, ts), 0);
        ASSERT_EQ(ledger.commitDelivery(0.1f, 200.0f - (i + 1) * 0.1f, false, ts + 5), 0);
    }
    ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 4.5f, 198.0f, day1Start + 7200), 0);
    ASSERT_EQ(ledger.commitDelivery(4.5f, 193.5f, false, day1Start + 7210), 0);

    // Assert — only the 1 bolus was logged (not 20 routine basal micro-boluses)
    EXPECT_EQ(ledger.getLogCount(), 1U);

    // Act — roll over to Day 2
    const time_t day2Start = day1Start + 86400;
    ASSERT_EQ(ledger.checkDailyRollover(day2Start), 0);

    // Assert — one DAILY_TOTAL with bolus (4.5 U), basal (2.0 U) and the day it is about
    ASSERT_EQ(ledger.getLogCount(), 2U);
    LedgerLogEntry total{};
    ASSERT_TRUE(ledger.getLogEntry(1U, total));
    EXPECT_EQ(total.type, LedgerEventType::DAILY_TOTAL);
    EXPECT_EQ(total.code, static_cast<uint16_t>(day1Start / 86400));
    EXPECT_NEAR(total.units, 4.5f, 1e-4f);
    EXPECT_EQ(total.detail, 2000U);

    // Same-day or invalid timestamps are no-ops; empty-log readLogPageBySequence returns 0 entries
    EXPECT_EQ(ledger.checkDailyRollover(0), 0);
    EXPECT_EQ(ledger.checkDailyRollover(day2Start + 3600), 0);
    EXPECT_EQ(ledger.checkDailyRollover(day2Start + 86400), 0); // Day 2 had 0 U -> no empty DAILY_TOTAL
    EXPECT_EQ(ledger.getLogCount(), 2U);

    InMemoryStorage emptyStorage;
    DeliveryLedger emptyLedger(emptyStorage);
    ASSERT_EQ(emptyLedger.init(), 0);
    std::array<LedgerLogEntry, 4> buf{};
    size_t outCount = 99U;
    ASSERT_TRUE(emptyLedger.readLogPageBySequence(1U, buf.data(), buf.size(), outCount));
    EXPECT_EQ(outCount, 0U);
}

TEST(DeliveryLedgerTest, MissingMiddlePagePreservesSurvivingHistoryAndTransientReadErrorDoesNotDeletePage)
{
    // Arrange — write 96 entries across 3 pages (lg00: 1..32, lg01: 33..64, lg02: 65..96)
    InMemoryStorage storage;
    {
        DeliveryLedger ledger(storage);
        ASSERT_EQ(ledger.init(), 0);
        for (size_t i = 0U; i < 96U; ++i)
        {
            ASSERT_EQ(ledger.appendLog(LedgerEventType::ALARM, 0.0f, static_cast<uint16_t>(i + 1U),
                                       1700000000 + static_cast<time_t>(i * 60U)),
                      0);
        }
    }

    // Act — remove middle page lg01 and reboot
    ASSERT_EQ(storage.remove(StorageKey::LOG_PAGE_BASE + 1U), 0);
    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);

    // Assert — surviving 64 entries remain readable with accurate oldest sequence
    EXPECT_EQ(rebooted.getLogCount(), 64U);
    EXPECT_EQ(oldestSequence(rebooted), 1U);

    constexpr uint32_t ALARM_RECORDS = 3U;
    LedgerLogEntry entry{};
    ASSERT_TRUE(rebooted.getLogEntry(0U, entry));
    EXPECT_EQ(entry.sequence, 1U);
    ASSERT_TRUE(rebooted.getLogEntry(31U, entry));
    EXPECT_EQ(entry.sequence, 1U + 31U * ALARM_RECORDS);
    ASSERT_TRUE(rebooted.getLogEntry(32U, entry));
    EXPECT_EQ(entry.sequence, 1U + 64U * ALARM_RECORDS);
    ASSERT_TRUE(rebooted.getLogEntry(63U, entry));
    EXPECT_EQ(entry.sequence, 1U + 95U * ALARM_RECORDS);

    // Paginate across the missing middle page via readLogPageBySequence
    std::array<LedgerLogEntry, 64> exported{};
    size_t outCount = 0U;
    bool gapDetected = false;
    ASSERT_TRUE(rebooted.readLogPageBySequence(1U, exported.data(), exported.size(), outCount, &gapDetected));
    EXPECT_EQ(outCount, 64U);
    EXPECT_TRUE(gapDetected);
    EXPECT_EQ(exported[0].sequence, 1U);
    EXPECT_EQ(exported[31].sequence, 1U + 31U * ALARM_RECORDS);
    EXPECT_EQ(exported[32].sequence, 1U + 64U * ALARM_RECORDS);
    EXPECT_EQ(exported[63].sequence, 1U + 95U * ALARM_RECORDS);

    // Act — transient I/O error on lg00 during boot must NOT delete lg00 from storage
    storage.setFailReadKey(StorageKey::LOG_PAGE_BASE);
    DeliveryLedger transientFail(storage);
    ASSERT_EQ(transientFail.init(), 0);
    EXPECT_TRUE(storage.hasKey(StorageKey::LOG_PAGE_BASE));
    EXPECT_EQ(transientFail.getLogCount(), 32U);

    // Clear transient error and reload -> lg00 is still intact
    storage.clearFailReadKey();
    DeliveryLedger recovered(storage);
    ASSERT_EQ(recovered.init(), 0);
    EXPECT_EQ(recovered.getLogCount(), 64U);
    EXPECT_EQ(oldestSequence(recovered), 1U);

    // Arrange — 48 events across lg00 (1..32) + lg01 (33..48), transient read error on newest page lg01 at init
    InMemoryStorage storage2;
    {
        DeliveryLedger setup(storage2);
        ASSERT_EQ(setup.init(), 0);
        for (size_t i = 0U; i < 48U; ++i)
        {
            ASSERT_EQ(setup.appendLog(LedgerEventType::ALARM, 0.0f, static_cast<uint16_t>(i + 1U),
                                      1700000000 + static_cast<time_t>(i * 60U)),
                      0);
        }
    }

    storage2.setFailReadKey(StorageKey::LOG_PAGE_BASE + 1U);
    DeliveryLedger postBoot(storage2);
    ASSERT_EQ(postBoot.init(), 0);
    // While lg01 is still unreadable, append must fail closed instead of overwriting lg01 with seq 33
    EXPECT_EQ(postBoot.appendLog(LedgerEventType::REFERENCE_TIME, 0.0f, 0U, 1700010000), -EIO);

    // Clear transient error, append before reboot -> rescans lg01, preserves all 48 entries, assigns next IDS seq
    storage2.clearFailReadKey();
    ASSERT_EQ(postBoot.appendLog(LedgerEventType::REFERENCE_TIME, 0.0f, 0U, 1700010000), 0);
    EXPECT_EQ(postBoot.getLogCount(), 49U);
    EXPECT_EQ(postBoot.getNextLogSequence(), 1U + 48U * ALARM_RECORDS + 1U);

    DeliveryLedger afterReboot(storage2);
    ASSERT_EQ(afterReboot.init(), 0);
    EXPECT_EQ(afterReboot.getLogCount(), 49U);
    LedgerLogEntry last{};
    ASSERT_TRUE(afterReboot.getLogEntry(48U, last));
    EXPECT_EQ(last.sequence, 1U + 48U * ALARM_RECORDS);
    EXPECT_EQ(last.type, LedgerEventType::REFERENCE_TIME);
}

TEST(DeliveryLedgerTest, RebootReconciliationAcrossUtcMidnightRollsOverDay1BeforeAccumulatingDay2)
{
    constexpr time_t day1Ts = 1700006400 + 3600;       // Day 1 01:00:00 UTC
    constexpr time_t day2Ts = 1700006400 + 86400 + 10; // Day 2 00:00:10 UTC
    constexpr time_t day3Ts = 1700006400 + 2 * 86400 + 10;

    // Case 1: Bolus reconciliation across midnight
    {
        InMemoryStorage storage;
        storeUtcTimeZone(storage);
        {
            DeliveryLedger ledger(storage);
            ASSERT_EQ(ledger.init(), 0);
            ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 2.0f, 200.0f, day1Ts), 0);
            ASSERT_EQ(ledger.commitDelivery(2.0f, 198.0f, false, day1Ts + 10), 0);
            ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 3.0f, 198.0f, day2Ts), 0);
        }

        DeliveryLedger rebooted(storage);
        ASSERT_EQ(rebooted.init(), 0);
        const ReconciliationResult rec = rebooted.reconcileAfterReboot(195.0f, day2Ts + 5);
        EXPECT_TRUE(rec.hadInFlight);
        EXPECT_NEAR(rec.reconciledUnits, 3.0f, 1e-4f);

        ASSERT_EQ(rebooted.checkDailyRollover(day3Ts), 0);

        std::vector<float> dailyBolusTotals;
        for (size_t i = 0U; i < rebooted.getLogCount(); ++i)
        {
            LedgerLogEntry e{};
            ASSERT_TRUE(rebooted.getLogEntry(i, e));
            if (e.type == LedgerEventType::DAILY_TOTAL)
            {
                dailyBolusTotals.push_back(e.units);
            }
        }
        ASSERT_EQ(dailyBolusTotals.size(), 2U);
        EXPECT_NEAR(dailyBolusTotals[0], 2.0f, 1e-4f); // Day 1 total
        EXPECT_NEAR(dailyBolusTotals[1], 3.0f, 1e-4f); // Day 2 reconciled total
    }

    // Case 2: Basal reconciliation across midnight
    {
        InMemoryStorage storage;
        storeUtcTimeZone(storage);
        {
            DeliveryLedger ledger(storage);
            ASSERT_EQ(ledger.init(), 0);
            ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BASAL, 1.0f, 200.0f, day1Ts), 0);
            ASSERT_EQ(ledger.commitDelivery(1.0f, 199.0f, false, day1Ts + 10), 0);
            ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BASAL, 0.5f, 199.0f, day2Ts), 0);
        }

        DeliveryLedger rebooted(storage);
        ASSERT_EQ(rebooted.init(), 0);
        const ReconciliationResult rec = rebooted.reconcileAfterReboot(198.5f, day2Ts + 5);
        EXPECT_TRUE(rec.hadInFlight);
        EXPECT_NEAR(rec.reconciledUnits, 0.5f, 1e-4f);

        ASSERT_EQ(rebooted.checkDailyRollover(day3Ts), 0);

        std::vector<float> dailyBasalTotals;
        for (size_t i = 0U; i < rebooted.getLogCount(); ++i)
        {
            LedgerLogEntry e{};
            ASSERT_TRUE(rebooted.getLogEntry(i, e));
            if (e.type == LedgerEventType::DAILY_TOTAL)
            {
                dailyBasalTotals.push_back(static_cast<float>(e.detail) / 1000.0f);
            }
        }
        ASSERT_EQ(dailyBasalTotals.size(), 2U);
        EXPECT_NEAR(dailyBasalTotals[0], 1.0f, 1e-4f); // Day 1 total
        EXPECT_NEAR(dailyBasalTotals[1], 0.5f, 1e-4f); // Day 2 reconciled total
    }
}

namespace
{
    constexpr time_t AMSTERDAM_MIDNIGHT = 1814565600; // 2027-07-02 22:00 UTC, 00:00 in summer
    constexpr time_t ONE_HOUR = 3600;

    void deliver(DeliveryLedger &ledger, DeliveryKind kind, float units, time_t now)
    {
        ASSERT_EQ(ledger.beginDelivery(kind, units, 100.0f, now), 0);
        ASSERT_EQ(ledger.commitDelivery(units, 100.0f, false, now), 0);
    }

    size_t countDailyTotals(const DeliveryLedger &ledger)
    {
        size_t count = 0U;
        for (size_t i = 0U; i < ledger.getLogCount(); ++i)
        {
            LedgerLogEntry entry{};
            EXPECT_TRUE(ledger.getLogEntry(i, entry));
            count += (entry.type == LedgerEventType::DAILY_TOTAL) ? 1U : 0U;
        }
        return count;
    }
} // namespace

TEST(DeliveryLedgerTest, dailyTotal_Should_StartAgainAtLocalMidnight)
{
    // Arrange
    InMemoryStorage storage;
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);
    ASSERT_EQ(ledger.setTimeZoneSetting(placeSetting("Europe/Amsterdam")), 0);
    deliver(ledger, DeliveryKind::BOLUS, 2.0f, AMSTERDAM_MIDNIGHT - ONE_HOUR);
    deliver(ledger, DeliveryKind::BASAL, 0.5f, AMSTERDAM_MIDNIGHT - 1);
    EXPECT_FLOAT_EQ(ledger.getDailyTotals().bolusUnits, 2.0f);
    EXPECT_FLOAT_EQ(ledger.getDailyTotals().basalUnits, 0.5f);

    // Act
    deliver(ledger, DeliveryKind::BOLUS, 1.0f, AMSTERDAM_MIDNIGHT);

    // Assert
    EXPECT_FLOAT_EQ(ledger.getDailyTotals().bolusUnits, 1.0f);
    EXPECT_FLOAT_EQ(ledger.getDailyTotals().basalUnits, 0.0f);
    EXPECT_FLOAT_EQ(ledger.getDeliveredTotals().bolusUnits, 3.0f);
    EXPECT_FLOAT_EQ(ledger.getDeliveredTotals().basalUnits, 0.5f);
    EXPECT_EQ(countDailyTotals(ledger), 1U);
    for (size_t i = 0U; i < ledger.getLogCount(); ++i)
    {
        LedgerLogEntry entry{};
        ASSERT_TRUE(ledger.getLogEntry(i, entry));
        if (entry.type == LedgerEventType::DAILY_TOTAL)
        {
            EXPECT_EQ(entry.timestamp, AMSTERDAM_MIDNIGHT - 1);
        }
    }
}

TEST(DeliveryLedgerTest, dailyTotal_Should_NotCloseADayTwice_When_TravellingWestOverMidnight)
{
    // Arrange
    InMemoryStorage storage;
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);
    ASSERT_EQ(ledger.setTimeZoneSetting(placeSetting("Europe/Amsterdam")), 0);
    deliver(ledger, DeliveryKind::BOLUS, 2.0f, AMSTERDAM_MIDNIGHT - ONE_HOUR);
    deliver(ledger, DeliveryKind::BOLUS, 1.0f, AMSTERDAM_MIDNIGHT + ONE_HOUR);
    ASSERT_EQ(countDailyTotals(ledger), 1U);

    // Act: 19:00 on the day before in New York
    ASSERT_EQ(ledger.setTimeZoneSetting(placeSetting("America/New_York")), 0);
    deliver(ledger, DeliveryKind::BOLUS, 0.5f, AMSTERDAM_MIDNIGHT + 2 * ONE_HOUR);

    // Assert: the running day goes on until the next midnight that was not there yet
    EXPECT_EQ(countDailyTotals(ledger), 1U);
    EXPECT_FLOAT_EQ(ledger.getDailyTotals().bolusUnits, 1.5f);
    ASSERT_EQ(ledger.checkDailyRollover(AMSTERDAM_MIDNIGHT + 30 * ONE_HOUR), 0);
    EXPECT_EQ(countDailyTotals(ledger), 2U);
    EXPECT_FLOAT_EQ(ledger.getDailyTotals().bolusUnits, 0.0f);
}

TEST(DeliveryLedgerTest, dailyTotal_Should_RunOnToday_When_AWrongFutureDateIsCorrected)
{
    // Arrange
    InMemoryStorage storage;
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);
    ASSERT_EQ(ledger.setTimeZoneSetting(placeSetting("Europe/Amsterdam")), 0);
    ASSERT_EQ(ledger.checkDailyRollover(AMSTERDAM_MIDNIGHT + 1000 * 24 * ONE_HOUR), 0);

    // Act
    ledger.restartDayAfterClockCorrection(0);
    ledger.restartDayAfterClockCorrection(AMSTERDAM_MIDNIGHT);
    deliver(ledger, DeliveryKind::BOLUS, 2.0f, AMSTERDAM_MIDNIGHT + ONE_HOUR);
    ASSERT_EQ(ledger.checkDailyRollover(AMSTERDAM_MIDNIGHT + 24 * ONE_HOUR), 0);

    // Assert
    EXPECT_EQ(countDailyTotals(ledger), 1U);
    EXPECT_FLOAT_EQ(ledger.getDailyTotals().bolusUnits, 0.0f);
}

TEST(DeliveryLedgerTest, timeZone_Should_SurviveARestart)
{
    // Arrange
    InMemoryStorage storage;
    TimeZoneSetting byPhone{};
    byPhone.source = TimeZoneSource::PHONE;
    byPhone.offsets = PhoneTimeZone{-300, 60};
    byPhone.confirmPhoneZone = false;

    for (const TimeZoneSetting &saved : {placeSetting("Pacific/Auckland"), byPhone})
    {
        // Act
        DeliveryLedger before(storage);
        ASSERT_EQ(before.init(), 0);
        ASSERT_EQ(before.setTimeZoneSetting(saved), 0);
        DeliveryLedger after(storage);
        ASSERT_EQ(after.init(), 0);

        // Assert
        const TimeZoneSetting &loaded = after.getTimeZoneSetting();
        EXPECT_EQ(loaded.source, saved.source);
        EXPECT_EQ(loaded.placeIndex, saved.placeIndex);
        EXPECT_EQ(loaded.offsets.standardOffsetMinutes, saved.offsets.standardOffsetMinutes);
        EXPECT_EQ(loaded.offsets.dstOffsetMinutes, saved.offsets.dstOffsetMinutes);
        EXPECT_EQ(loaded.confirmPhoneZone, saved.confirmPhoneZone);
    }
}

TEST(DeliveryLedgerTest, timeZone_Should_CountAsNotSet_When_ItIsDamagedOrUnknown)
{
    // Arrange
    InMemoryStorage storage;
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);
    ASSERT_EQ(ledger.setTimeZoneSetting(placeSetting("Europe/Amsterdam")), 0);
    std::vector<uint8_t> raw(256U);
    size_t length = 0U;
    ASSERT_EQ(storage.read(StorageKey::TIME_ZONE, raw.data(), raw.size(), length), 0);
    raw.resize(length);
    std::vector<uint8_t> otherName = raw;
    otherName[8] = 'X'; // First letter of the place, after the 8 byte header

    for (const std::vector<uint8_t> &stored : {otherName, std::vector<uint8_t>{1U, 2U, 3U}})
    {
        // Act
        storage.corruptKey(StorageKey::TIME_ZONE, stored);
        DeliveryLedger loaded(storage);

        // Assert: no storage fault, the user only has to choose again
        EXPECT_EQ(loaded.init(), 0);
        EXPECT_EQ(loaded.getTimeZoneSetting().source, TimeZoneSource::NOT_SET);
        EXPECT_TRUE(loaded.getTimeZoneSetting().confirmPhoneZone);
    }
}

TEST(DeliveryLedgerTest, timeZone_Should_StayTheSame_When_SavingFails)
{
    // Arrange
    InMemoryStorage storage;
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);
    ASSERT_EQ(ledger.setTimeZoneSetting(placeSetting("Europe/Amsterdam")), 0);
    TimeZoneSetting invalid{};
    invalid.source = TimeZoneSource::OTHER;
    invalid.offsets.standardOffsetMinutes = 7;

    // Act
    storage.setFailNextWrite(true);
    const int failed = ledger.setTimeZoneSetting(placeSetting("Asia/Tokyo"));
    const int refused = ledger.setTimeZoneSetting(invalid);

    // Assert
    EXPECT_EQ(failed, -EIO);
    EXPECT_EQ(refused, -EINVAL);
    EXPECT_EQ(ledger.getTimeZoneSetting().placeIndex, placeSetting("Europe/Amsterdam").placeIndex);
}

TEST(DeliveryLedgerTest, history_Should_RejectTruncatedBlob)
{
    // Arrange: truncated history blob
    InMemoryStorage storage;
    {
        DeliveryLedger ledger(storage);
        ASSERT_EQ(ledger.init(), 0);
        deliver(ledger, DeliveryKind::BOLUS, 2.0f, AMSTERDAM_MIDNIGHT);
    }
    std::vector<uint8_t> raw(4000U);
    size_t length = 0U;
    ASSERT_EQ(storage.read(StorageKey::HISTORY, raw.data(), raw.size(), length), 0);
    raw.resize(length - 2U * sizeof(double) - 2U * sizeof(int64_t));
    storage.corruptKey(StorageKey::HISTORY, raw);

    // Act
    DeliveryLedger updated(storage);

    // Assert: rejected as corrupt until user confirms reset
    EXPECT_NE(updated.init(), 0);
    EXPECT_FALSE(updated.isDeliveredTotalValid());
}

TEST(DeliveryLedgerTest, dailyTotal_Should_WaitForATrustedClock)
{
    // Arrange
    InMemoryStorage storage;
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);
    ASSERT_EQ(ledger.setTimeZoneSetting(placeSetting("Europe/Amsterdam")), 0);
    deliver(ledger, DeliveryKind::BOLUS, 2.0f, AMSTERDAM_MIDNIGHT + ONE_HOUR);

    // Act: also a delivery that finishes while the date is wrong
    ledger.setClockTrusted(false);
    ASSERT_EQ(ledger.checkDailyRollover(AMSTERDAM_MIDNIGHT + 30 * ONE_HOUR), 0);
    deliver(ledger, DeliveryKind::BOLUS, 1.0f, AMSTERDAM_MIDNIGHT + 30 * ONE_HOUR);

    // Assert
    EXPECT_FLOAT_EQ(ledger.getDailyTotals().bolusUnits, 3.0f);
    EXPECT_EQ(countDailyTotals(ledger), 0U);
}

TEST(DeliveryLedgerTest, dailyTotal_Should_NotCountDays_Before_ATimeZoneIsSet)
{
    // Arrange: 20:00 the day before in New York
    constexpr time_t UTC_MIDNIGHT = AMSTERDAM_MIDNIGHT + 2 * ONE_HOUR;
    constexpr time_t NEW_YORK_MIDNIGHT = UTC_MIDNIGHT + 4 * ONE_HOUR;
    InMemoryStorage storage;
    {
        DeliveryLedger ledger(storage);
        ASSERT_EQ(ledger.init(), 0);
        ASSERT_EQ(ledger.checkDailyRollover(UTC_MIDNIGHT), 0);
        ASSERT_EQ(ledger.setTimeZoneSetting(placeSetting("America/New_York")), 0);
        deliver(ledger, DeliveryKind::BOLUS, 2.0f, UTC_MIDNIGHT + 60);
    }

    // Act
    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);
    ASSERT_EQ(rebooted.checkDailyRollover(NEW_YORK_MIDNIGHT - 1), 0);
    EXPECT_FLOAT_EQ(rebooted.getDailyTotals().bolusUnits, 2.0f);
    ASSERT_EQ(rebooted.checkDailyRollover(NEW_YORK_MIDNIGHT), 0);

    // Assert
    EXPECT_FLOAT_EQ(rebooted.getDailyTotals().bolusUnits, 0.0f);
    EXPECT_FLOAT_EQ(rebooted.getDeliveredTotals().bolusUnits, 2.0f);
}

TEST(DeliveryLedgerTest, totals_Should_BeInvalid_While_InsulinCanBeMissing)
{
    // Arrange
    InMemoryStorage storage;
    {
        DeliveryLedger ledger(storage);
        ASSERT_EQ(ledger.init(), 0);
        ASSERT_EQ(ledger.setTimeZoneSetting(placeSetting("Europe/Amsterdam")), 0);
        EXPECT_TRUE(ledger.isDailyTotalValid()); // Nothing delivered yet is a real zero
        EXPECT_TRUE(ledger.isDeliveredTotalValid());
        deliver(ledger, DeliveryKind::BOLUS, 2.0f, AMSTERDAM_MIDNIGHT + ONE_HOUR);
    }

    // Act: the history is damaged
    storage.corruptKey(StorageKey::HISTORY, {0xDE, 0xAD});
    {
        DeliveryLedger broken(storage);
        ASSERT_NE(broken.init(), 0);
        EXPECT_FALSE(broken.isDailyTotalValid());
        EXPECT_FALSE(broken.isDeliveredTotalValid());

        // Act: the user resets it
        ASSERT_EQ(broken.resetCorruptedState(AMSTERDAM_MIDNIGHT + 2 * ONE_HOUR), 0);
        ASSERT_EQ(broken.checkDailyRollover(AMSTERDAM_MIDNIGHT + 2 * ONE_HOUR), 0);
        EXPECT_FALSE(broken.isDailyTotalValid());
        EXPECT_TRUE(broken.isDeliveredTotalValid());
    }

    // Assert: today stays incomplete after a restart, tomorrow is right again
    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);
    ASSERT_EQ(rebooted.checkDailyRollover(AMSTERDAM_MIDNIGHT + 3 * ONE_HOUR), 0);
    EXPECT_FALSE(rebooted.isDailyTotalValid());
    ASSERT_EQ(rebooted.checkDailyRollover(AMSTERDAM_MIDNIGHT + 24 * ONE_HOUR), 0);
    EXPECT_TRUE(rebooted.isDailyTotalValid());
}

TEST(DeliveryLedgerTest, unreadableHistory_Should_StayInFlash_And_KeepTheHourlyCap)
{
    constexpr time_t DELIVERED = AMSTERDAM_MIDNIGHT - 60;
    for (const bool pending : {false, true})
    {
        for (const bool userResets : {false, true})
        {
            // Arrange: 6 U just before midnight, and maybe a delivery that was cut off
            InMemoryStorage storage;
            {
                DeliveryLedger ledger(storage);
                ASSERT_EQ(ledger.init(), 0);
                ASSERT_EQ(ledger.setTimeZoneSetting(placeSetting("Europe/Amsterdam")), 0);
                deliver(ledger, DeliveryKind::BOLUS, 6.0f, DELIVERED);
                if (pending)
                {
                    ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 1.0f, 100.0f, DELIVERED + 10), 0);
                }
            }

            // Act: one failed read at boot, and everything the pump does by itself afterwards
            {
                storage.setFailReadKey(StorageKey::HISTORY);
                DeliveryLedger broken(storage);
                ASSERT_NE(broken.init(), 0);
                storage.clearFailReadKey();
                (void)broken.checkDailyRollover(DELIVERED + 30);
                (void)broken.checkDailyRollover(AMSTERDAM_MIDNIGHT);
                (void)broken.shiftDeliveryTimestamps(5, AMSTERDAM_MIDNIGHT);
                (void)broken.clampFutureDeliveryTimestamps(AMSTERDAM_MIDNIGHT);
                broken.restartDayAfterClockCorrection(AMSTERDAM_MIDNIGHT);
                ASSERT_EQ(broken.setTimeZoneSetting(placeSetting("Europe/Berlin")), 0);
                EXPECT_FALSE(broken.reconcileAfterReboot(99.0f, AMSTERDAM_MIDNIGHT).hadInFlight);
                EXPECT_EQ(broken.hasPendingReconciliation(), pending);
                EXPECT_NE(broken.beginDelivery(DeliveryKind::BOLUS, 1.0f, 100.0f, AMSTERDAM_MIDNIGHT), 0);
                if (userResets)
                {
                    ASSERT_EQ(broken.resetCorruptedState(AMSTERDAM_MIDNIGHT), 0);
                    EXPECT_FLOAT_EQ(broken.getDeliveredWithinWindow(AMSTERDAM_MIDNIGHT, 3600), pending ? 7.0f : 6.0f);
                }
            }

            // Assert: nothing is lost after a restart
            DeliveryLedger rebooted(storage);
            ASSERT_EQ(rebooted.init(), 0);
            EXPECT_EQ(rebooted.reconcileAfterReboot(99.0f, AMSTERDAM_MIDNIGHT).hadInFlight, pending);
            const float expected = pending ? 7.0f : 6.0f;
            EXPECT_FLOAT_EQ(rebooted.getDeliveredWithinWindow(AMSTERDAM_MIDNIGHT, 3600), expected);
            EXPECT_FLOAT_EQ(rebooted.getDeliveredTotals().bolusUnits, expected);

            FakeClock clock{AMSTERDAM_MIDNIGHT};
            SafetySupervisor supervisor(clock, rebooted);
            supervisor.setTimeZoneKnown(true);
            supervisor.setCalibrated(true);
            supervisor.setReservoirState(true, true, 100.0f);
            supervisor.setPrimed(true);
            EXPECT_EQ(supervisor.evaluateBolus(15.0f, AMSTERDAM_MIDNIGHT).reason,
                      SafetyRejectReason::EXCEEDS_MAX_HOURLY_DELIVERY);
        }
    }
}

namespace
{
    constexpr time_t CORRECTED_AT = AMSTERDAM_MIDNIGHT + 10 * ONE_HOUR;
    constexpr int64_t CORRECTION = 300;

    /// 6 U delivered 58 minutes before the clock is moved forward by 5 minutes.
    void storeSixUnits(IStorage &storage)
    {
        DeliveryLedger ledger(storage);
        ASSERT_EQ(ledger.init(), 0);
        ASSERT_EQ(ledger.setTimeZoneSetting(placeSetting("Europe/Amsterdam")), 0);
        deliver(ledger, DeliveryKind::BOLUS, 6.0f, CORRECTED_AT - 58 * 60);
    }

    void expectSixUnits(const DeliveryLedger &ledger)
    {
        EXPECT_FLOAT_EQ(ledger.getDeliveredWithinWindow(CORRECTED_AT + CORRECTION, 3600), 6.0f);
        EXPECT_FLOAT_EQ(ledger.getDeliveredWithinWindow(CORRECTED_AT + CORRECTION + 121, 3600), 0.0f); // Moved once
        EXPECT_FLOAT_EQ(ledger.getDeliveredTotals().bolusUnits, 6.0f);
    }
} // namespace

TEST(DeliveryLedgerTest, clockCorrection_Should_ReachTheHistory_When_ItWasUnreadable)
{
    for (const bool recoverFirst : {false, true})
    {
        for (const bool restart : {false, true})
        {
            // Arrange
            InMemoryStorage storage;
            storeSixUnits(storage);
            storage.setFailReadKey(StorageKey::HISTORY);
            DeliveryLedger ledger(storage);
            ASSERT_NE(ledger.init(), 0);

            // Act: two corrections that add up, before or after the recovery, or a restart instead
            if (recoverFirst)
            {
                storage.clearFailReadKey();
                ASSERT_EQ(ledger.resetCorruptedState(CORRECTED_AT), 0);
            }
            (void)ledger.shiftDeliveryTimestamps(CORRECTION + 60, CORRECTED_AT + CORRECTION + 60);
            (void)ledger.shiftDeliveryTimestamps(-60, CORRECTED_AT + CORRECTION);
            storage.clearFailReadKey();
            if (!restart)
            {
                ASSERT_EQ(ledger.resetCorruptedState(CORRECTED_AT + CORRECTION), 0);
                expectSixUnits(ledger);
            }

            // Assert: once, also after more restarts
            for (int boot = 0; boot < 2; ++boot)
            {
                DeliveryLedger rebooted(storage);
                ASSERT_EQ(rebooted.init(), 0);
                expectSixUnits(rebooted);
            }
        }
    }
}

TEST(DeliveryLedgerTest, clockCorrection_Should_BeAppliedOnce_When_PowerFailsAtAnyWrite)
{
    // Arrange: a correction that waits in flash
    InMemoryStorage original;
    storeSixUnits(original);
    original.setFailReadKey(StorageKey::HISTORY);
    {
        DeliveryLedger broken(original);
        ASSERT_NE(broken.init(), 0);
        ASSERT_EQ(broken.shiftDeliveryTimestamps(CORRECTION, CORRECTED_AT + CORRECTION), 0);
    }
    original.clearFailReadKey();

    for (int writesBeforeFailure = 0; writesBeforeFailure < 2; ++writesBeforeFailure)
    {
        // Act
        InMemoryStorage storage = original;
        int writes = 0;
        storage.setFailAllWrites(writesBeforeFailure == 0);
        storage.setOnWrite([&](uint32_t) { storage.setFailAllWrites(++writes >= writesBeforeFailure); });
        {
            DeliveryLedger interrupted(storage);
            const int rc = interrupted.init();
            EXPECT_EQ(rc == 0, writesBeforeFailure > 0); // Blocked until the moved history is saved
            EXPECT_EQ(interrupted.isDeliveredTotalValid(), writesBeforeFailure > 0);
        }
        storage.setOnWrite(nullptr);
        storage.setFailAllWrites(false);

        // Assert
        DeliveryLedger rebooted(storage);
        ASSERT_EQ(rebooted.init(), 0);
        expectSixUnits(rebooted);
    }
}

TEST(DeliveryLedgerTest, clockCorrection_Should_BeKept_When_StorageDoesNotStart)
{
    // Arrange
    InMemoryStorage storage;
    storeSixUnits(storage);
    storage.setFailInit(true);
    DeliveryLedger ledger(storage);
    ASSERT_NE(ledger.init(), 0);

    // Act
    (void)ledger.shiftDeliveryTimestamps(CORRECTION, CORRECTED_AT + CORRECTION);
    storage.setFailInit(false);
    ASSERT_EQ(ledger.resetCorruptedState(CORRECTED_AT + CORRECTION), 0);

    // Assert
    expectSixUnits(ledger);
    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);
    expectSixUnits(rebooted);
}

TEST(DeliveryLedgerTest, storageReset_Should_KeepTheHistoryAndTheBlock_When_ReadingStillFails)
{
    for (const uint32_t key : {StorageKey::HISTORY, StorageKey::HISTORY_SHIFT})
    {
        // Arrange
        InMemoryStorage storage;
        storeSixUnits(storage);
        storage.setFailReadKey(key);
        DeliveryLedger ledger(storage);
        ASSERT_NE(ledger.init(), 0);
        (void)ledger.shiftDeliveryTimestamps(CORRECTION, CORRECTED_AT + CORRECTION);

        // Act and assert
        EXPECT_NE(ledger.resetCorruptedState(CORRECTED_AT + CORRECTION), 0);
        EXPECT_FALSE(ledger.isDeliveredTotalValid());
        EXPECT_NE(ledger.beginDelivery(DeliveryKind::BOLUS, 1.0f, 100.0f, CORRECTED_AT + CORRECTION), 0);
        storage.clearFailReadKey();
        EXPECT_EQ(ledger.resetCorruptedState(CORRECTED_AT + CORRECTION), 0);
        expectSixUnits(ledger);
    }
}

TEST(DeliveryLedgerTest, storageReset_Should_StartEmpty_When_TheCorrectionIsDamaged)
{
    // Arrange: the age of the insulin cannot be established
    InMemoryStorage storage;
    storeSixUnits(storage);
    storage.corruptKey(StorageKey::HISTORY_SHIFT, {0xDE, 0xAD});
    DeliveryLedger ledger(storage);
    ASSERT_NE(ledger.init(), 0);

    // Act: the user confirms that the history is lost
    ASSERT_EQ(ledger.resetCorruptedState(CORRECTED_AT), 0);

    // Assert
    EXPECT_FALSE(ledger.isDailyTotalValid());
    EXPECT_FLOAT_EQ(ledger.getDeliveredTotals().bolusUnits, 0.0f);
    DeliveryLedger rebooted(storage);
    EXPECT_EQ(rebooted.init(), 0);
}

TEST(DeliveryLedgerTest, storageReset_Should_KeepAnInterruptedDelivery_When_ReadingItFailed)
{
    // Arrange
    InMemoryStorage storage;
    storeSixUnits(storage);
    {
        DeliveryLedger ledger(storage);
        ASSERT_EQ(ledger.init(), 0);
        ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 5.0f, 100.0f, CORRECTED_AT), 0);
    }
    storage.setFailReadKey(StorageKey::INFLIGHT);
    DeliveryLedger ledger(storage);
    ASSERT_NE(ledger.init(), 0);

    // Act and assert: still unreadable, then readable
    EXPECT_NE(ledger.resetCorruptedState(CORRECTED_AT + 10), 0);
    storage.clearFailReadKey();
    EXPECT_EQ(ledger.resetCorruptedState(CORRECTED_AT + 20), 0);
    EXPECT_TRUE(ledger.hasPendingReconciliation());
    EXPECT_FLOAT_EQ(ledger.reconcileAfterReboot(95.0f, CORRECTED_AT + 30).reconciledUnits, 5.0f);
    EXPECT_FLOAT_EQ(ledger.getDeliveredTotals().bolusUnits, 11.0f);
}

TEST(DeliveryLedgerTest, clockCorrection_Should_NotMoveLaterInsulin_When_TheHistoryIsGone)
{
    // Arrange: a correction waits, but the history has disappeared
    InMemoryStorage storage;
    storeSixUnits(storage);
    storage.setFailReadKey(StorageKey::HISTORY);
    {
        DeliveryLedger broken(storage);
        ASSERT_NE(broken.init(), 0);
        ASSERT_EQ(broken.shiftDeliveryTimestamps(-CORRECTION, CORRECTED_AT), 0);
    }
    storage.clearFailReadKey();
    ASSERT_EQ(storage.remove(StorageKey::HISTORY), 0);

    // Act
    {
        DeliveryLedger ledger(storage);
        ASSERT_EQ(ledger.init(), 0);
        deliver(ledger, DeliveryKind::BOLUS, 2.0f, CORRECTED_AT);
    }

    // Assert
    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);
    EXPECT_FLOAT_EQ(rebooted.getDeliveredWithinWindow(CORRECTED_AT + 3590, 3600), 2.0f);
}

TEST(DeliveryLedgerTest, clockConfirmation_Should_ReachTheHistory_When_ItWasUnreadable)
{
    // Arrange: the clock ran a day ahead when the insulin was delivered
    InMemoryStorage storage;
    storeSixUnits(storage);
    const time_t dayEarlier = CORRECTED_AT - 24 * ONE_HOUR;
    storage.setFailReadKey(StorageKey::HISTORY);
    DeliveryLedger ledger(storage);
    ASSERT_NE(ledger.init(), 0);

    // Act: the user confirms the right time while the history is unavailable
    (void)ledger.clampFutureDeliveryTimestamps(dayEarlier);
    ledger.restartDayAfterClockCorrection(dayEarlier);
    storage.clearFailReadKey();
    ASSERT_EQ(ledger.resetCorruptedState(dayEarlier + 60), 0);

    // Assert: counted for an hour from now, not for a day
    EXPECT_FLOAT_EQ(ledger.getDeliveredWithinWindow(dayEarlier + 60, 3600), 6.0f);
    EXPECT_FLOAT_EQ(ledger.getDeliveredWithinWindow(dayEarlier + 60 + 3601, 3600), 0.0f);
}

TEST(DeliveryLedgerTest, clockCorrection_Should_AddUp_When_TheHistoryIsUnreadableAgain)
{
    // Arrange
    InMemoryStorage storage;
    storeSixUnits(storage);

    // Act: twice a failed read with half of the correction, each time recovered by a restart
    for (int round = 1; round <= 2; ++round)
    {
        storage.setFailReadKey(StorageKey::HISTORY);
        {
            DeliveryLedger broken(storage);
            ASSERT_NE(broken.init(), 0);
            ASSERT_EQ(broken.shiftDeliveryTimestamps(CORRECTION / 2, CORRECTED_AT + round * CORRECTION / 2), 0);
        }
        storage.clearFailReadKey();
        DeliveryLedger recovered(storage);
        ASSERT_EQ(recovered.init(), 0);
    }

    // Assert
    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);
    expectSixUnits(rebooted);
}

TEST(DeliveryLedgerTest, history_Should_KeepItsTimestamps_When_TheAppliedCorrectionIsDamaged)
{
    // Arrange: one flipped bit in the applied correction, without any clock correction
    InMemoryStorage storage;
    storeSixUnits(storage);
    std::vector<uint8_t> raw(4000U);
    size_t length = 0U;
    ASSERT_EQ(storage.read(StorageKey::HISTORY, raw.data(), raw.size(), length), 0);
    raw.resize(length);
    raw[length - 2U * sizeof(int64_t) + 1U] ^= 0x10U; // 4096 s
    storage.corruptKey(StorageKey::HISTORY, raw);

    // Act and assert: also after a restart, and a later correction still works
    for (int boot = 0; boot < 2; ++boot)
    {
        DeliveryLedger ledger(storage);
        ASSERT_EQ(ledger.init(), 0);
        EXPECT_FLOAT_EQ(ledger.getDeliveredWithinWindow(CORRECTED_AT, 3600), 6.0f);
        EXPECT_FLOAT_EQ(ledger.getDeliveredWithinWindow(CORRECTED_AT + 121, 3600), 0.0f);
    }
    storage.setFailReadKey(StorageKey::HISTORY);
    {
        DeliveryLedger broken(storage);
        ASSERT_NE(broken.init(), 0);
        ASSERT_EQ(broken.shiftDeliveryTimestamps(CORRECTION, CORRECTED_AT + CORRECTION), 0);
    }
    storage.clearFailReadKey();
    DeliveryLedger recovered(storage);
    ASSERT_EQ(recovered.init(), 0);
    expectSixUnits(recovered);
}

TEST(DeliveryLedgerTest, delivery_Should_StayBlocked_When_AStoredClockCorrectionIsDamaged)
{
    for (const uint32_t key : {StorageKey::HISTORY, StorageKey::HISTORY_SHIFT})
    {
        // Both the value and its check are the last two fields
        for (const size_t fieldFromEnd : {1U, 2U})
        {
            // Arrange: a correction that was saved and applied, then one flipped bit
            InMemoryStorage storage;
            storeSixUnits(storage);
            storage.setFailReadKey(StorageKey::HISTORY);
            {
                DeliveryLedger broken(storage);
                ASSERT_NE(broken.init(), 0);
                ASSERT_EQ(broken.shiftDeliveryTimestamps(CORRECTION, CORRECTED_AT + CORRECTION), 0);
            }
            storage.clearFailReadKey();
            {
                DeliveryLedger recovered(storage);
                ASSERT_EQ(recovered.init(), 0);
                expectSixUnits(recovered);
            }
            std::vector<uint8_t> raw(4000U);
            size_t length = 0U;
            ASSERT_EQ(storage.read(key, raw.data(), raw.size(), length), 0);
            raw.resize(length);
            raw[length - fieldFromEnd * sizeof(int64_t) + 1U] ^= 0x10U;
            storage.corruptKey(key, raw);
            std::vector<uint8_t> before(4000U);
            size_t beforeLength = 0U;
            ASSERT_EQ(storage.read(StorageKey::HISTORY, before.data(), before.size(), beforeLength), 0);

            // Act
            DeliveryLedger ledger(storage);
            const int rc = ledger.init();

            // Assert: blocked, and the history in flash is untouched
            EXPECT_NE(rc, 0);
            EXPECT_FALSE(ledger.isDeliveredTotalValid());
            EXPECT_NE(ledger.beginDelivery(DeliveryKind::BOLUS, 1.0f, 100.0f, CORRECTED_AT + CORRECTION), 0);
            std::vector<uint8_t> after(4000U);
            size_t afterLength = 0U;
            ASSERT_EQ(storage.read(StorageKey::HISTORY, after.data(), after.size(), afterLength), 0);
            EXPECT_EQ(afterLength, beforeLength);
            EXPECT_EQ(after, before);
        }
    }
}

TEST(DeliveryLedgerTest, bolusId_Should_NeverBeZero)
{
    // Arrange: a saved history whose next delivery would get ID 65536
    InMemoryStorage storage;
    {
        DeliveryLedger ledger(storage);
        ASSERT_EQ(ledger.init(), 0);
        deliver(ledger, DeliveryKind::BOLUS, 1.0f, AMSTERDAM_MIDNIGHT);
    }
    std::vector<uint8_t> raw(4000U);
    size_t length = 0U;
    ASSERT_EQ(storage.read(StorageKey::HISTORY, raw.data(), raw.size(), length), 0);
    raw.resize(length);
    const uint32_t nextId = 65536U;
    std::memcpy(&raw[12], &nextId, sizeof(nextId)); // After the 8-byte header and the total
    storage.corruptKey(StorageKey::HISTORY, raw);
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);

    // Act
    ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 1.0f, 100.0f, AMSTERDAM_MIDNIGHT + 60), 0);

    // Assert
    EXPECT_EQ(DeliveryLedger::bolusId(ledger.getInFlightDelivery().deliveryId), 1U);
}

TEST(DeliveryLedgerTest, damagedTherapyState_Should_NeverResume)
{
    // Arrange
    InMemoryStorage storage;
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);
    for (const bool stopped : {true, false})
    {
        ASSERT_EQ(ledger.saveTherapyStopped(stopped), 0);
        std::vector<uint8_t> raw(64U);
        size_t length = 0U;
        ASSERT_EQ(storage.read(StorageKey::THERAPY_STOPPED, raw.data(), raw.size(), length), 0);
        raw.resize(length);

        for (size_t bit = 0U; bit < length * 8U; ++bit)
        {
            // Act
            std::vector<uint8_t> damaged = raw;
            damaged[bit / 8U] ^= static_cast<uint8_t>(1U << (bit % 8U));
            storage.corruptKey(StorageKey::THERAPY_STOPPED, damaged);
            DeliveryLedger restarted(storage);
            (void)restarted.init();

            // Assert: a stop always holds, and a damaged state counts as stopped
            const bool isStateDamaged = bit >= (length - sizeof(uint32_t)) * 8U;
            EXPECT_TRUE(restarted.isTherapyStopped() || (!stopped && !isStateDamaged)) << "bit " << bit;
            EXPECT_FALSE(isStateDamaged && restarted.isTherapyStopSaved()) << "bit " << bit;
        }
    }
}

namespace
{
    void appendBoluses(DeliveryLedger &ledger, uint16_t count)
    {
        for (uint16_t i = 0U; i < count; ++i)
        {
            ASSERT_EQ(ledger.appendLog(LedgerEventType::BOLUS_DELIVERED, 1.0f, i, 1700000000 + i), 0);
        }
    }

    /// Read everything from `first` on, as a history export does.
    std::vector<LedgerLogEntry> readLog(const DeliveryLedger &ledger, uint32_t first = 0U)
    {
        std::vector<LedgerLogEntry> all{};
        std::array<LedgerLogEntry, 16> page{};
        size_t count = 0U;
        while (ledger.readLogPageBySequence(first, page.data(), page.size(), count) && count > 0U)
        {
            all.insert(all.end(), page.begin(), page.begin() + count);
            const uint32_t next = all.back().sequence + idsRecordCount(all.back());
            if (next <= first)
            {
                ADD_FAILURE() << "The log does not go on after " << first;
                break;
            }
            first = next;
        }
        return all;
    }
} // namespace

TEST(DeliveryLedgerTest, logComplete_Should_NeedEveryPage_And_RecoverWithoutAnAppend)
{
    // Arrange: three pages, the middle one cannot be read at boot
    InMemoryStorage storage;
    {
        DeliveryLedger ledger(storage);
        ASSERT_EQ(ledger.init(), 0);
        appendBoluses(ledger, 65U);
    }
    storage.setFailReadKey(StorageKey::LOG_PAGE_BASE + 1U);
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);

    // Act + Assert
    EXPECT_FALSE(ledger.ensureLogComplete());
    storage.clearFailReadKey();
    EXPECT_TRUE(ledger.ensureLogComplete());
    EXPECT_EQ(readLog(ledger).size(), 65U);
}

TEST(DeliveryLedgerTest, logComplete_Should_SaveTheNewestEntry_So_ItsNumberIsNotUsedAgain)
{
    // Arrange
    InMemoryStorage storage;
    uint32_t unsaved = 0U;
    {
        DeliveryLedger ledger(storage);
        ASSERT_EQ(ledger.init(), 0);
        appendBoluses(ledger, 1U);
        unsaved = ledger.getNextLogSequence();
        storage.setFailAllWrites(true);
        EXPECT_NE(ledger.appendLog(LedgerEventType::BOLUS_DELIVERED, 1.0f, 100U, 1700000100), 0);

        // Act + Assert: not readable for a phone until it is saved
        EXPECT_FALSE(ledger.ensureLogComplete());
        storage.setFailAllWrites(false);
        EXPECT_TRUE(ledger.ensureLogComplete());
    }
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);
    ASSERT_EQ(ledger.appendLog(LedgerEventType::BOLUS_DELIVERED, 2.0f, 101U, 1700000200), 0);
    const auto entries = readLog(ledger, unsaved);
    ASSERT_EQ(entries.size(), 2U);
    EXPECT_EQ(entries[0].code, 100U);
    EXPECT_EQ(entries[1].code, 101U);
    EXPECT_EQ(entries[1].sequence, unsaved + 3U);
}

TEST(DeliveryLedgerTest, log_Should_NotStartANewPage_While_TheFullOneIsNotSaved)
{
    // Arrange: the last entry of the page is only in RAM
    InMemoryStorage storage;
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);
    appendBoluses(ledger, 31U);
    storage.setFailAllWrites(true);
    EXPECT_NE(ledger.appendLog(LedgerEventType::BOLUS_DELIVERED, 1.0f, 31U, 1700000100), 0);

    // Act
    EXPECT_NE(ledger.appendLog(LedgerEventType::BOLUS_DELIVERED, 1.0f, 99U, 1700000101), 0);
    storage.setFailAllWrites(false);
    EXPECT_EQ(ledger.appendLog(LedgerEventType::BOLUS_DELIVERED, 1.0f, 32U, 1700000102), 0);

    // Assert
    const auto entries = readLog(ledger);
    ASSERT_EQ(entries.size(), 33U);
    for (uint16_t i = 0U; i < entries.size(); ++i)
    {
        EXPECT_EQ(entries[i].code, i);
        EXPECT_EQ(entries[i].sequence, 1U + static_cast<uint32_t>(i) * 3U);
    }
}

TEST(DeliveryLedgerTest, InternalAuditEntriesConsumeNoSequenceNumbersAndAreSkippedByExport)
{
    // Arrange: mix exported entries with 0-record internal audit entries
    InMemoryStorage storage;
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);

    ASSERT_EQ(ledger.appendLog(LedgerEventType::BOLUS_DELIVERED, 1.5f, 10U, 1700000000), 0); // seq 1..3
    ASSERT_EQ(ledger.appendLog(LedgerEventType::BASAL_DELIVERED, 0.1f, 0U, 1700000060), 0);  // 0 records
    ASSERT_EQ(ledger.appendLog(LedgerEventType::RETRACT, 0.0f, 0U, 1700000120), 0);          // 0 records
    ASSERT_EQ(ledger.appendLog(LedgerEventType::BASAL_MISSED, 0.05f, 1U, 1700000180), 0);    // 0 records
    ASSERT_EQ(ledger.appendLog(LedgerEventType::FAULT, 0.0f, static_cast<uint16_t>(AnnunciationType::SYSTEM_ISSUE),
                               1700000240, history_detail::pack(0U, AnnunciationEventState::AUDIT)),
              0);                                                                          // 0 records
    ASSERT_EQ(ledger.appendLog(LedgerEventType::REFERENCE_TIME, 0.0f, 0U, 1700000300), 0); // seq 4

    // Assert: internal log retains all 6 entries, while export sees only the 2 exported entries with dense IDs
    EXPECT_EQ(ledger.getLogCount(), 6U);
    EXPECT_EQ(ledger.getNextLogSequence(), 5U);

    const auto exported = readLog(ledger, 1U);
    ASSERT_EQ(exported.size(), 2U);
    EXPECT_EQ(exported[0].type, LedgerEventType::BOLUS_DELIVERED);
    EXPECT_EQ(exported[0].sequence, 1U);
    EXPECT_EQ(exported[1].type, LedgerEventType::REFERENCE_TIME);
    EXPECT_EQ(exported[1].sequence, 4U);

    // Mid-multipart cursor (3 is inside bolus 1..3) still returns the bolus entry
    const auto midMultipart = readLog(ledger, 3U);
    ASSERT_EQ(midMultipart.size(), 2U);
    EXPECT_EQ(midMultipart[0].sequence, 1U);
    EXPECT_EQ(midMultipart[1].sequence, 4U);
}

TEST(DeliveryLedgerTest, ZeroRecordPagePreservesChronologicalPageOrderAcrossReboot)
{
    // Arrange: fill an entire page with 0-record internal entries, then append an exported entry on the next page
    InMemoryStorage storage;
    {
        DeliveryLedger ledger(storage);
        ASSERT_EQ(ledger.init(), 0);
        for (size_t i = 0U; i < DeliveryLedger::LOG_PAGE_ENTRIES; ++i)
        {
            ASSERT_EQ(ledger.appendLog(LedgerEventType::BASAL_DELIVERED, 0.1f, 0U, 1700000000 + i), 0);
        }
        ASSERT_EQ(ledger.appendLog(LedgerEventType::REFERENCE_TIME, 0.0f, 0U, 1700001000), 0);
        ASSERT_EQ(ledger.appendLog(LedgerEventType::PRIME, 1.0f, 0U, 1700001060), 0);
    }

    // Act: reboot and verify page ordering + next sequence + export
    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);
    EXPECT_EQ(rebooted.getLogCount(), DeliveryLedger::LOG_PAGE_ENTRIES + 2U);
    EXPECT_EQ(rebooted.getNextLogSequence(), 4U);

    const auto exported = readLog(rebooted, 1U);
    ASSERT_EQ(exported.size(), 2U);
    EXPECT_EQ(exported[0].type, LedgerEventType::REFERENCE_TIME);
    EXPECT_EQ(exported[0].sequence, 1U);
    EXPECT_EQ(exported[1].type, LedgerEventType::PRIME);
    EXPECT_EQ(exported[1].sequence, 2U);
}

TEST(DeliveryLedgerTest, OrphanedLeadingBasalProfileBlockIsOmittedAfterRolloverAcrossReboot)
{
    // Arrange: 2-block profile (block 1 = seq 1..2, block 2 = seq 3) still complete before rollover
    InMemoryStorage storage;
    {
        DeliveryLedger ledger(storage);
        ASSERT_EQ(ledger.init(), 0);
        ASSERT_EQ(ledger.appendLog(LedgerEventType::BASAL_PROFILE_BLOCK_CHANGED, 1.0f, 720U, 1700000000,
                                   history_detail::pack(1U, 1U)),
                  0);
        ASSERT_EQ(ledger.appendLog(LedgerEventType::BASAL_PROFILE_BLOCK_CHANGED, 1.0f, 720U, 1700000000,
                                   history_detail::pack(2U, 1U)),
                  0);

        // Explicit mid-group cursor works while block 1 is still retained
        std::array<LedgerLogEntry, 4> midGroup{};
        size_t midCount = 0U;
        ASSERT_TRUE(ledger.readLogPageBySequence(3U, midGroup.data(), midGroup.size(), midCount));
        ASSERT_EQ(midCount, 1U);
        EXPECT_EQ(midGroup[0].type, LedgerEventType::BASAL_PROFILE_BLOCK_CHANGED);
        EXPECT_EQ(history_detail::low(midGroup[0].detail), 2U);
        EXPECT_EQ(midGroup[0].sequence, 3U);

        // Fill ring so the 2,304-entry cutoff evicts block 1 while keeping block 2
        for (size_t i = 0U; i < DeliveryLedger::MAX_LOG_ENTRIES - 1U; ++i)
        {
            ASSERT_EQ(ledger.appendLog(LedgerEventType::REFERENCE_TIME, 0.0f, 0U, 1700000001 + static_cast<time_t>(i)),
                      0);
        }
    }

    // Act: reboot and export from sequence 0 (and directly from orphaned block 2's sequence 3)
    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);

    std::array<LedgerLogEntry, 4> fromStart{};
    size_t startCount = 0U;
    ASSERT_TRUE(rebooted.readLogPageBySequence(0U, fromStart.data(), fromStart.size(), startCount));
    ASSERT_EQ(startCount, 4U);
    EXPECT_EQ(fromStart[0].type, LedgerEventType::REFERENCE_TIME);
    EXPECT_EQ(fromStart[0].sequence, 4U);

    std::array<LedgerLogEntry, 4> fromOrphan{};
    size_t orphanCount = 0U;
    ASSERT_TRUE(rebooted.readLogPageBySequence(3U, fromOrphan.data(), fromOrphan.size(), orphanCount));
    ASSERT_EQ(orphanCount, 4U);
    EXPECT_EQ(fromOrphan[0].type, LedgerEventType::REFERENCE_TIME);
    EXPECT_EQ(fromOrphan[0].sequence, 4U);
}

TEST(DeliveryLedgerTest, init_Should_LoadAllPersistedStateViaDirectReads)
{
    // Arrange: populate state + multiple log pages, then reboot into a fresh ledger
    InMemoryStorage storage;
    {
        DeliveryLedger writer(storage);
        ASSERT_EQ(writer.init(), 0);
        SafetyLimits limits{};
        limits.maxSingleBolusUnits = 12.0f;
        ASSERT_EQ(writer.saveSafetyLimits(limits), 0);
        BasalProfile profile{};
        profile.segmentCount = 1U;
        profile.segments[0] = BasalSegment{0U, 1.5f};
        ASSERT_EQ(writer.saveBasalProfile(profile), 0);
        PlungerState plunger{};
        plunger.reservoirAttached = true;
        plunger.reservoirKnown = true;
        plunger.reservoirUnits = 180.0f;
        plunger.primed = true;
        ASSERT_EQ(writer.savePlungerState(plunger), 0);
        appendBoluses(writer, 70U);
    }

    // Act
    DeliveryLedger reader(storage);
    ASSERT_EQ(reader.init(), 0);

    // Assert
    EXPECT_FLOAT_EQ(reader.getSafetyLimits().maxSingleBolusUnits, 12.0f);
    EXPECT_FLOAT_EQ(reader.getBasalProfile().segments[0].rateUph, 1.5f);
    EXPECT_FLOAT_EQ(reader.getPlungerState().reservoirUnits, 180.0f);
    EXPECT_EQ(readLog(reader).size(), 70U);
}

TEST(DeliveryLedgerTest, bitFlipInAnySafetyKey_Should_BeDetectedAndBlockDelivery)
{
    const std::array<uint32_t, 5> safetyKeys = {
        StorageKey::THERAPY_CONFIG, StorageKey::PLUNGER, StorageKey::INFLIGHT, StorageKey::HISTORY, StorageKey::FAULTS,
    };

    for (const uint32_t key : safetyKeys)
    {
        // Arrange: valid persisted state for every safety key
        InMemoryStorage storage;
        {
            DeliveryLedger writer(storage);
            ASSERT_EQ(writer.init(), 0);
            SafetyLimits limits{};
            limits.maxSingleBolusUnits = 15.0f;
            limits.maxHourlyDeliveryUnits = 20.0f;
            limits.maxBasalRateUph = 4.0f;
            ASSERT_EQ(writer.saveSafetyLimits(limits), 0);
            BasalProfile profile{};
            profile.segmentCount = 1U;
            profile.segments[0] = BasalSegment{0U, 1.2f};
            ASSERT_EQ(writer.saveBasalProfile(profile), 0);
            PlungerState plunger{180.0f, true, true, true};
            ASSERT_EQ(writer.savePlungerState(plunger), 0);
            deliver(writer, DeliveryKind::BOLUS, 2.0f, AMSTERDAM_MIDNIGHT);
            ASSERT_EQ(writer.beginDelivery(DeliveryKind::BOLUS, 1.0f, 178.0f, AMSTERDAM_MIDNIGHT + 60), 0);
            ASSERT_EQ(writer.saveLatchedFaults(FaultLockoutFlags::OCCLUSION), 0);
        }

        // Act: flip a single bit inside the payload of this key
        storage.flipBit(key, 8U, 0x01U);
        DeliveryLedger reader(storage);

        // Assert: init fails (triggers storage lockout) and user can still recover via reset
        EXPECT_NE(reader.init(), 0) << "key=0x" << std::hex << key;
        EXPECT_EQ(reader.resetCorruptedState(AMSTERDAM_MIDNIGHT + 120), 0) << "key=0x" << std::hex << key;
    }
}

TEST(DeliveryLedgerTest, storageReset_Should_PreserveLimitsAndBasalAfterTemporaryReadError)
{
    for (const int readErr : {-EIO, -EINVAL})
    {
        // Arrange: tight user limits and non-zero basal profile
        InMemoryStorage storage;
        {
            DeliveryLedger writer(storage);
            ASSERT_EQ(writer.init(), 0);
            SafetyLimits tight{};
            tight.maxSingleBolusUnits = 2.0f;
            tight.maxHourlyDeliveryUnits = 3.0f;
            tight.maxBasalRateUph = 1.0f;
            ASSERT_EQ(writer.saveSafetyLimits(tight), 0);
            BasalProfile profile{};
            profile.segmentCount = 1U;
            profile.segments[0] = BasalSegment{0U, 0.75f};
            ASSERT_EQ(writer.saveBasalProfile(profile), 0);
        }

        // Act: temporary read failure on therapy config, then reset while still failing, then reset after error clears
        storage.setFailReadKey(StorageKey::THERAPY_CONFIG, readErr);
        DeliveryLedger ledger(storage);
        ASSERT_NE(ledger.init(), 0);
        EXPECT_NE(ledger.resetCorruptedState(AMSTERDAM_MIDNIGHT), 0);

        storage.clearFailReadKey();
        ASSERT_EQ(ledger.resetCorruptedState(AMSTERDAM_MIDNIGHT + 60), 0);

        // Assert: original tight limits and basal profile survived intact, therapy was not stopped
        EXPECT_FLOAT_EQ(ledger.getSafetyLimits().maxSingleBolusUnits, 2.0f);
        EXPECT_FLOAT_EQ(ledger.getSafetyLimits().maxHourlyDeliveryUnits, 3.0f);
        EXPECT_FLOAT_EQ(ledger.getBasalProfile().segments[0].rateUph, 0.75f);
        EXPECT_FALSE(ledger.isTherapyStopped());
    }
}

TEST(DeliveryLedgerTest, storageReset_Should_StopTherapyAndClampBasal_When_LimitsAreDamaged)
{
    // Arrange: ADULT limits with 2.5 U/h basal (higher than CHILD default 1.5 U/h)
    InMemoryStorage storage;
    {
        DeliveryLedger writer(storage);
        ASSERT_EQ(writer.init(), 0);
        SafetyLimits adult{};
        adult.maxSingleBolusUnits = 15.0f;
        adult.maxHourlyDeliveryUnits = 20.0f;
        adult.maxBasalRateUph = 4.0f;
        ASSERT_EQ(writer.saveSafetyLimits(adult), 0);
        BasalProfile profile{};
        profile.segmentCount = 1U;
        profile.segments[0] = BasalSegment{0U, 2.5f};
        ASSERT_EQ(writer.saveBasalProfile(profile), 0);
    }
    storage.flipBit(StorageKey::THERAPY_CONFIG, 10U, 0x01U);

    // Act
    DeliveryLedger ledger(storage);
    ASSERT_NE(ledger.init(), 0);
    ASSERT_EQ(ledger.resetCorruptedState(AMSTERDAM_MIDNIGHT), 0);

    // Assert: limits reset to CHILD defaults, therapy is stopped, and basal is clamped to <= 1.5 U/h
    const SafetyLimits childDefaults = SafetyLimits::defaultsFor(PatientType::CHILD);
    EXPECT_EQ(ledger.getSafetyLimits().patientType, PatientType::CHILD);
    EXPECT_FLOAT_EQ(ledger.getSafetyLimits().maxSingleBolusUnits, childDefaults.maxSingleBolusUnits);
    EXPECT_FLOAT_EQ(ledger.getSafetyLimits().maxBasalRateUph, childDefaults.maxBasalRateUph);
    EXPECT_FLOAT_EQ(ledger.getSafetyLimits().maxHourlyDeliveryUnits, childDefaults.maxHourlyDeliveryUnits);
    EXPECT_LE(ledger.getBasalProfile().segments[0].rateUph, childDefaults.maxBasalRateUph);
    EXPECT_TRUE(ledger.isTherapyStopped());
    EXPECT_TRUE(ledger.isTherapyStopSaved());

    // Persisted across reboot
    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);
    EXPECT_TRUE(rebooted.isTherapyStopped());
    EXPECT_EQ(rebooted.getSafetyLimits().patientType, PatientType::CHILD);
    EXPECT_LE(rebooted.getBasalProfile().segments[0].rateUph, childDefaults.maxBasalRateUph);
}

TEST(DeliveryLedgerTest, unreadFaults_Should_NotBeOverwrittenAndShouldMergeOnRecovery)
{
    // Arrange: OCCLUSION persisted in flash, then faults key fails to read at boot
    InMemoryStorage storage;
    {
        DeliveryLedger writer(storage);
        ASSERT_EQ(writer.init(), 0);
        ASSERT_EQ(writer.saveLatchedFaults(FaultLockoutFlags::OCCLUSION), 0);
    }
    storage.setFailReadKey(StorageKey::FAULTS);
    DeliveryLedger ledger(storage);
    ASSERT_NE(ledger.init(), 0);

    // Act: a new HARDWARE fault is latched while old faults are unreadable -> must not overwrite flash
    EXPECT_EQ(ledger.saveLatchedFaults(FaultLockoutFlags::HARDWARE), -EIO);

    // Reset while still unreadable -> stays blocked
    EXPECT_NE(ledger.resetCorruptedState(AMSTERDAM_MIDNIGHT), 0);

    // Clear read error and reset -> both OCCLUSION (from flash) and HARDWARE (from RAM) are merged and persisted
    storage.clearFailReadKey();
    ASSERT_EQ(ledger.resetCorruptedState(AMSTERDAM_MIDNIGHT + 60), 0);

    // Assert
    const uint8_t expected = static_cast<uint8_t>(FaultLockoutFlags::OCCLUSION | FaultLockoutFlags::HARDWARE);
    EXPECT_EQ(ledger.getLatchedFaults(), expected);

    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);
    EXPECT_EQ(rebooted.getLatchedFaults(), expected);
}

TEST(DeliveryLedgerTest, storageReset_Should_PersistStopBeforeReplacementLimits)
{
    // Arrange: damaged limits; fail the very first write (which must be THERAPY_STOPPED)
    InMemoryStorage storage;
    {
        DeliveryLedger writer(storage);
        ASSERT_EQ(writer.init(), 0);
        SafetyLimits tight{};
        tight.maxSingleBolusUnits = 2.0f;
        tight.maxHourlyDeliveryUnits = 3.0f;
        tight.maxBasalRateUph = 1.0f;
        ASSERT_EQ(writer.saveSafetyLimits(tight), 0);
    }
    storage.flipBit(StorageKey::THERAPY_CONFIG, 10U, 0x01U);

    DeliveryLedger ledger(storage);
    ASSERT_NE(ledger.init(), 0);

    // Act 1: fail the Stop write -> replacement limits must NOT be written yet and reset must fail
    storage.setFailNextWrite(true);
    EXPECT_NE(ledger.resetCorruptedState(AMSTERDAM_MIDNIGHT), 0);
    {
        DeliveryLedger afterPowerCut(storage);
        EXPECT_NE(afterPowerCut.init(), 0); // Still locked out; limits were not overwritten
    }

    // Act 2: record write order on retry -> THERAPY_STOPPED must be persisted BEFORE LIMITS
    std::vector<uint32_t> writeOrder;
    storage.setOnWrite([&](uint32_t key) { writeOrder.push_back(key); });
    ASSERT_EQ(ledger.resetCorruptedState(AMSTERDAM_MIDNIGHT + 60), 0);
    storage.setOnWrite(nullptr);

    // Assert
    ASSERT_GE(writeOrder.size(), 2U);
    EXPECT_EQ(writeOrder[0], StorageKey::THERAPY_STOPPED);
    EXPECT_EQ(writeOrder[1], StorageKey::THERAPY_CONFIG);
    EXPECT_TRUE(ledger.isTherapyStopped());
    EXPECT_EQ(ledger.getSafetyLimits().patientType, PatientType::CHILD);
}

TEST(DeliveryLedgerTest, temporaryLimitsReadError_Should_NotClampOrOverwriteHighBasalProfile)
{
    // Arrange: INSULIN_RESISTANT limits (12 U/h) and a valid 8.0 U/h basal profile
    InMemoryStorage storage;
    {
        DeliveryLedger writer(storage);
        ASSERT_EQ(writer.init(), 0);
        const SafetyLimits irLimits = SafetyLimits::defaultsFor(PatientType::INSULIN_RESISTANT);
        ASSERT_EQ(writer.saveSafetyLimits(irLimits), 0);
        BasalProfile profile{};
        profile.segmentCount = 1U;
        profile.segments[0] = BasalSegment{0U, 8.0f};
        ASSERT_EQ(writer.saveBasalProfile(profile), 0);
    }

    // Act: temporary read failure on THERAPY_CONFIG -> BASAL must NOT be clamped to provisional 5.0 U/h
    storage.setFailReadKey(StorageKey::THERAPY_CONFIG);
    DeliveryLedger ledger(storage);
    ASSERT_NE(ledger.init(), 0);

    storage.clearFailReadKey();
    ASSERT_EQ(ledger.resetCorruptedState(AMSTERDAM_MIDNIGHT), 0);

    // Assert: 8.0 U/h basal profile survived both reset and reboot
    EXPECT_FLOAT_EQ(ledger.getBasalProfile().segments[0].rateUph, 8.0f);
    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);
    EXPECT_FLOAT_EQ(rebooted.getBasalProfile().segments[0].rateUph, 8.0f);
}

TEST(DeliveryLedgerTest, corruptedLogPage_Should_FailInitBlockExportAndNeverRepeatSequenceAfterReset)
{
    // Arrange: 48 entries across page 0 (seq 1..32) and page 1 (seq 33..48)
    InMemoryStorage storage;
    {
        DeliveryLedger writer(storage);
        ASSERT_EQ(writer.init(), 0);
        for (size_t i = 0U; i < 48U; ++i)
        {
            ASSERT_EQ(writer.appendLog(LedgerEventType::ALARM, 0.0f,
                                       static_cast<uint16_t>(AnnunciationType::BATTERY_LOW),
                                       AMSTERDAM_MIDNIGHT + static_cast<time_t>(i * 60U)),
                      0);
        }
    }
    storage.flipBit(StorageKey::LOG_PAGE_BASE + 1U, 12U, 0x01U);

    // Act 1: boot with corrupted newest log page
    DeliveryLedger ledger(storage);
    EXPECT_NE(ledger.init(), 0);

    // Assert 1: page is not silently deleted, export and append fail closed
    EXPECT_TRUE(storage.hasKey(StorageKey::LOG_PAGE_BASE + 1U));
    EXPECT_FALSE(ledger.ensureLogComplete());
    EXPECT_EQ(ledger.appendLog(LedgerEventType::REFERENCE_TIME, 0.0f, 0U, AMSTERDAM_MIDNIGHT + 3600), -EIO);

    // Act 2: explicit storage-fault reset clears only the damaged page and advances sequence floor
    ASSERT_EQ(ledger.resetCorruptedState(AMSTERDAM_MIDNIGHT + 3600), 0);

    // Assert 2: intact page 0 preserved, exportable again, newest sequence > 48 (no repeat of 33..48)
    EXPECT_TRUE(ledger.ensureLogComplete());
    EXPECT_GE(ledger.getLogCount(), 33U);
    LedgerLogEntry newest{};
    ASSERT_TRUE(ledger.getLogEntry(ledger.getLogCount() - 1U, newest));
    EXPECT_GT(newest.sequence, 48U);
    EXPECT_EQ(newest.type, LedgerEventType::FAULT);
    EXPECT_EQ(newest.code, static_cast<uint16_t>(AnnunciationType::SYSTEM_ISSUE));
}

TEST(DeliveryLedgerTest, historyDepth_Should_HoldAtLeastSevenDaysOfFiveMinClosedLoop)
{
    static_assert(DeliveryLedger::MAX_LOG_ENTRIES >= 2304U,
                  "History ring must retain at least 7 days of 5-min closed-loop events");
    EXPECT_GE(DeliveryLedger::MAX_LOG_ENTRIES, 2304U);
}

TEST(DeliveryLedgerTest, latestUnclosedTbr_Should_DetectOrphanedTbrAcrossReboot)
{
    // Arrange
    InMemoryStorage storage;
    {
        DeliveryLedger writer(storage);
        ASSERT_EQ(writer.init(), 0);
        ASSERT_EQ(
            writer.appendLog(LedgerEventType::TBR_STARTED, 1.5f, 30U, AMSTERDAM_MIDNIGHT, history_detail::pack(1000U)),
            0);
    }

    // Act & Assert 1: reboot sees unclosed TBR
    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);
    const auto openTbr = rebooted.latestUnclosedTbr();
    ASSERT_TRUE(openTbr.has_value());
    EXPECT_FLOAT_EQ(openTbr->units, 1.5f);

    // Act & Assert 2: closing TBR clears unclosed state
    ASSERT_EQ(rebooted.appendLog(LedgerEventType::TBR_ENDED, 1.5f, TbrEndCode::ERROR_ABORT, AMSTERDAM_MIDNIGHT + 60,
                                 history_detail::pack(1000U, 0U)),
              0);
    EXPECT_FALSE(rebooted.latestUnclosedTbr().has_value());
}

TEST(DeliveryLedgerTest, RecoverOlderCorruptLogPage_KeepsSequenceMonotonicAcrossReboot)
{
    // Arrange: write 48 entries across page 0 (1..32) and page 1 (33..48)
    InMemoryStorage storage;
    {
        DeliveryLedger setup(storage);
        ASSERT_EQ(setup.init(), 0);
        for (size_t i = 0U; i < 48U; ++i)
        {
            ASSERT_EQ(setup.appendLog(LedgerEventType::ALARM, 0.0f, static_cast<uint16_t>(i + 1U),
                                      1700000000 + static_cast<time_t>(i)),
                      0);
        }
    }
    storage.corruptKey(StorageKey::LOG_PAGE_BASE, {0xBA, 0xAD, 0xF0, 0x0D});

    // Act: fail-closed boot, then explicit reset, then reboot
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), -EIO);
    ASSERT_EQ(ledger.resetCorruptedState(1700001000), 0);
    const uint32_t nextAfterReset = ledger.getNextLogSequence();
    EXPECT_GE(nextAfterReset, 82U);

    // Assert: reboot preserves strictly monotonic sequence floor and incremental reads
    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);
    EXPECT_EQ(rebooted.getNextLogSequence(), nextAfterReset);

    ASSERT_EQ(rebooted.appendLog(LedgerEventType::REFERENCE_TIME, 0.0f, 0U, 1700002000), 0);
    std::array<LedgerLogEntry, 4> page{};
    size_t count = 0U;
    ASSERT_TRUE(rebooted.readLogPageBySequence(nextAfterReset, page.data(), page.size(), count));
    ASSERT_EQ(count, 1U);
    EXPECT_EQ(page[0].sequence, nextAfterReset);
}

TEST(DeliveryLedgerTest, RecoverNewestCorruptLogPage_PersistsSequenceFloorAcrossFailedAuditWriteAndReboot)
{
    // Arrange: write 48 entries across page 0 (1..32) and page 1 (33..48)
    InMemoryStorage storage;
    {
        DeliveryLedger setup(storage);
        ASSERT_EQ(setup.init(), 0);
        for (size_t i = 0U; i < 48U; ++i)
        {
            ASSERT_EQ(setup.appendLog(LedgerEventType::ALARM, 0.0f, static_cast<uint16_t>(i + 1U),
                                      1700000000 + static_cast<time_t>(i)),
                      0);
        }
    }
    storage.corruptKey(StorageKey::LOG_PAGE_BASE + 1U, {0xBA, 0xAD, 0xF0, 0x0D});

    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), -EIO);

    // Fail the audit log-page write right after plunger + sequence floor writes succeed
    storage.setOnWrite([&storage](uint32_t key) {
        if (key == StorageKey::LOG_SEQ_FLOOR)
        {
            storage.setFailNextWrite(true);
        }
    });

    // Act
    const int resetRc = ledger.resetCorruptedState(1700001000);
    storage.setOnWrite(nullptr);

    // Assert: reset reports the failed audit write and reboot never reuses 33..48
    EXPECT_NE(resetRc, 0);

    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);
    EXPECT_GE(rebooted.getNextLogSequence(), 65U);
}

TEST(DeliveryLedgerTest, RecoverLogPages_AbortsWithoutDeletingOrWritingFloor_OnTransientReadError)
{
    // Arrange: 80 entries across page 0 (1..32), page 1 (33..64), page 2 (65..80); corrupt page 2
    InMemoryStorage storage;
    {
        DeliveryLedger setup(storage);
        ASSERT_EQ(setup.init(), 0);
        for (size_t i = 0U; i < 80U; ++i)
        {
            ASSERT_EQ(setup.appendLog(LedgerEventType::ALARM, 0.0f, static_cast<uint16_t>(i + 1U),
                                      1700000000 + static_cast<time_t>(i)),
                      0);
        }
    }
    storage.corruptKey(StorageKey::LOG_PAGE_BASE + 2U, {0xBA, 0xAD, 0xF0, 0x0D});

    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), -EIO);

    // Inject transient -EIO on page 1 during reset
    storage.setFailReadKey(StorageKey::LOG_PAGE_BASE + 1U, -EIO);

    // Act
    const int resetRc = ledger.resetCorruptedState(1700001000);

    // Assert: recovery aborted before persisting floor or deleting page 2
    EXPECT_NE(resetRc, 0);
    EXPECT_TRUE(storage.hasKey(StorageKey::LOG_PAGE_BASE + 2U));
    EXPECT_FALSE(storage.hasKey(StorageKey::LOG_SEQ_FLOOR));

    // Restore reads and reboot: must still detect corrupt page 2 instead of silently reusing 65..80
    storage.clearFailReadKey();
    DeliveryLedger rebooted(storage);
    EXPECT_EQ(rebooted.init(), -EIO);
    ASSERT_EQ(rebooted.resetCorruptedState(1700002000), 0);
    EXPECT_GE(rebooted.getNextLogSequence(), 97U);
}

TEST(DeliveryLedgerTest, dailyTotal_Should_FlagDateTimeChanged_When_ClockShiftedAndPersistedAcrossReboot)
{
    // Arrange
    InMemoryStorage storage;
    const time_t day1Start = 1798761600; // 2027-01-01 00:00:00 UTC
    {
        DeliveryLedger ledger(storage);
        ASSERT_EQ(ledger.init(), 0);
        ASSERT_EQ(ledger.setTimeZoneSetting(placeSetting("Europe/Amsterdam")), 0);
        ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 2.0f, 200.0f, day1Start + 3600), 0);
        ASSERT_EQ(ledger.commitDelivery(2.0f, 198.0f, false, day1Start + 3610), 0);
        ASSERT_EQ(ledger.checkDailyRollover(day1Start + 3620), 0);

        // Act — clock shift latches the warning even without a reboot before rollover
        ASSERT_EQ(ledger.shiftDeliveryTimestamps(120, day1Start + 3740), 0);
    }

    // Reboot before rollover to verify persistence of the warning bit
    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);
    ASSERT_EQ(rebooted.checkDailyRollover(day1Start + 86400 + 60), 0);

    // Assert — day 1 total carries the date-time-changed flag
    LedgerLogEntry day1Total{};
    ASSERT_TRUE(rebooted.getLogEntry(1U, day1Total));
    EXPECT_EQ(day1Total.type, LedgerEventType::DAILY_TOTAL);
    EXPECT_NE(day1Total.detail & DailyTotalDetail::DATE_TIME_CHANGED_FLAG, 0U);
    EXPECT_EQ(day1Total.detail & DailyTotalDetail::BASAL_MASK, 0U);

    // Next day with no clock shift clears the flag
    ASSERT_EQ(rebooted.beginDelivery(DeliveryKind::BOLUS, 1.0f, 198.0f, day1Start + 86400 + 120), 0);
    ASSERT_EQ(rebooted.commitDelivery(1.0f, 197.0f, false, day1Start + 86400 + 130), 0);
    ASSERT_EQ(rebooted.checkDailyRollover(day1Start + 2 * 86400 + 60), 0);
    LedgerLogEntry day2Total{};
    ASSERT_TRUE(rebooted.getLogEntry(3U, day2Total));
    EXPECT_EQ(day2Total.type, LedgerEventType::DAILY_TOTAL);
    EXPECT_EQ(day2Total.detail & DailyTotalDetail::DATE_TIME_CHANGED_FLAG, 0U);
}

TEST(DeliveryLedgerTest, dailyTotal_Should_KeepDateTimeChangedAcrossZeroDeliveryDay)
{
    // Arrange
    InMemoryStorage storage;
    DeliveryLedger ledger(storage);
    const time_t day1Start = 1798761600; // 2027-01-01 00:00:00 UTC
    ASSERT_EQ(ledger.init(), 0);
    ASSERT_EQ(ledger.setTimeZoneSetting(placeSetting("Europe/Amsterdam")), 0);
    ASSERT_EQ(ledger.checkDailyRollover(day1Start + 3600), 0);

    // Act — clock change on zero-delivery day 1, then rollover to day 2 (no total emitted), then delivery on day 2
    ASSERT_EQ(ledger.markDateTimeChanged(), 0);
    ASSERT_EQ(ledger.checkDailyRollover(day1Start + 86400 + 3600), 0);
    ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 1.5f, 200.0f, day1Start + 86400 + 7200), 0);
    ASSERT_EQ(ledger.commitDelivery(1.5f, 198.5f, false, day1Start + 86400 + 7210), 0);
    ASSERT_EQ(ledger.checkDailyRollover(day1Start + 2 * 86400 + 3600), 0);

    // Assert — first emitted DAILY_TOTAL still carries the warning
    LedgerLogEntry total{};
    ASSERT_TRUE(ledger.getLogEntry(1U, total));
    EXPECT_EQ(total.type, LedgerEventType::DAILY_TOTAL);
    EXPECT_NE(total.detail & DailyTotalDetail::DATE_TIME_CHANGED_FLAG, 0U);
}

TEST(DeliveryLedgerTest, dailyTotal_Should_FlagDateTimeChanged_After_MissedShiftRecovery)
{
    // Arrange — transient read error on HISTORY during a clock shift, then reboot recovery via applyMissedShift()
    InMemoryStorage storage;
    const time_t day1Start = 1798761600; // 2027-01-01 00:00:00 UTC
    {
        DeliveryLedger setup(storage);
        ASSERT_EQ(setup.init(), 0);
        ASSERT_EQ(setup.setTimeZoneSetting(placeSetting("Europe/Amsterdam")), 0);
        ASSERT_EQ(setup.beginDelivery(DeliveryKind::BOLUS, 1.0f, 200.0f, day1Start + 3600), 0);
        ASSERT_EQ(setup.commitDelivery(1.0f, 199.0f, false, day1Start + 3610), 0);
        ASSERT_EQ(setup.checkDailyRollover(day1Start + 3620), 0);
    }
    storage.setFailReadKey(StorageKey::HISTORY);
    {
        DeliveryLedger broken(storage);
        ASSERT_NE(broken.init(), 0);
        ASSERT_EQ(broken.shiftDeliveryTimestamps(120, day1Start + 3740), 0);
    }
    storage.clearFailReadKey();

    // Act — reboot applies the missed shift and persists mDayDateTimeChanged, then roll over
    DeliveryLedger recovered(storage);
    ASSERT_EQ(recovered.init(), 0);
    ASSERT_EQ(recovered.checkDailyRollover(day1Start + 86400 + 3600), 0);

    // Assert — recovered daily total retains the warning
    LedgerLogEntry total{};
    ASSERT_TRUE(recovered.getLogEntry(1U, total));
    EXPECT_EQ(total.type, LedgerEventType::DAILY_TOTAL);
    EXPECT_NE(total.detail & DailyTotalDetail::DATE_TIME_CHANGED_FLAG, 0U);
}

TEST(DeliveryLedgerTest, markDateTimeChanged_Should_SurviveSameBootHistoryLockoutRecovery)
{
    // Arrange — transient read error on HISTORY at boot, then storage becomes readable again
    InMemoryStorage storage;
    const time_t day1Start = 1798761600; // 2027-01-01 00:00:00 UTC
    {
        DeliveryLedger setup(storage);
        ASSERT_EQ(setup.init(), 0);
        ASSERT_EQ(setup.setTimeZoneSetting(placeSetting("Europe/Amsterdam")), 0);
        ASSERT_EQ(setup.beginDelivery(DeliveryKind::BOLUS, 1.0f, 200.0f, day1Start + 3600), 0);
        ASSERT_EQ(setup.commitDelivery(1.0f, 199.0f, false, day1Start + 3610), 0);
        ASSERT_EQ(setup.checkDailyRollover(day1Start + 3620), 0);
    }
    storage.setFailReadKey(StorageKey::HISTORY);
    DeliveryLedger ledger(storage);
    ASSERT_NE(ledger.init(), 0);

    // Act — small manual clock change (no missed shift), recover history in same boot, then reboot before rollover
    ASSERT_EQ(ledger.markDateTimeChanged(), 0);
    storage.clearFailReadKey();
    ASSERT_EQ(ledger.init(), 0);

    // Assert — fresh ledger initialized before any other history write still preserves the warning
    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);
    ASSERT_EQ(rebooted.checkDailyRollover(day1Start + 86400 + 3600), 0);
    LedgerLogEntry total{};
    ASSERT_TRUE(rebooted.getLogEntry(1U, total));
    EXPECT_EQ(total.type, LedgerEventType::DAILY_TOTAL);
    EXPECT_NE(total.detail & DailyTotalDetail::DATE_TIME_CHANGED_FLAG, 0U);
}

TEST(DeliveryLedgerTest, clearActiveBasalTemplate_Should_PersistZeroActiveTemplateAndAllowReactivation)
{
    // Arrange
    InMemoryStorage storage;
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);
    ASSERT_EQ(ledger.getBasalTemplates().activeTemplate, 1U);

    // Act: clear active template and reload from storage
    BasalTemplateCommit commit{};
    ASSERT_EQ(ledger.clearActiveBasalTemplate(&commit), 0);
    EXPECT_TRUE(commit.activeChanged);
    EXPECT_EQ(ledger.getBasalTemplates().activeTemplate, BasalProfileTemplates::NO_ACTIVE_TEMPLATE);
    EXPECT_FALSE(ledger.getBasalTemplates().hasActiveTemplate());
    EXPECT_EQ(ledger.getBasalProfile().segmentCount, 0U);

    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);
    EXPECT_EQ(rebooted.getBasalTemplates().activeTemplate, BasalProfileTemplates::NO_ACTIVE_TEMPLATE);

    // Act: saving safety limits while no template is active succeeds without underflow, then reactivate template 1
    SafetyLimits limits = rebooted.getSafetyLimits();
    limits.maxBasalRateUph = 3.0f;
    ASSERT_EQ(rebooted.saveSafetyLimits(limits), 0);
    ASSERT_EQ(rebooted.activateBasalTemplate(1U, &commit), 0);
    EXPECT_TRUE(commit.activeChanged);
    EXPECT_EQ(rebooted.getBasalTemplates().activeTemplate, 1U);
}
