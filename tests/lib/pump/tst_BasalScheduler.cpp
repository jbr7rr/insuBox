#include "mocks/TestTimeZone.h"
#include <gtest/gtest.h>
#include <pump/BasalScheduler.h>

#include <limits>

namespace
{
    constexpr time_t DAY_ZERO = 1700006400; // Exact UTC midnight (1700006400 % 86400 == 0)

    BasalProfile makeDayNightProfile()
    {
        BasalProfile profile{};
        profile.segmentCount = 3U;
        profile.segments[0] = BasalSegment{0U, 0.6f};    // 00:00 - 06:00: 0.6 U/h
        profile.segments[1] = BasalSegment{360U, 1.2f};  // 06:00 - 22:00: 1.2 U/h
        profile.segments[2] = BasalSegment{1320U, 1.8f}; // 22:00 - 24:00: 1.8 U/h
        return profile;
    }
} // namespace

TEST(BasalSchedulerTest, FirstTickAnchorsWithZeroCatchUpAndAccumulatesNormally)
{
    // Arrange
    BasalScheduler scheduler(0.05f, 600);
    ASSERT_TRUE(scheduler.setProfile(makeDayNightProfile()));

    // Act
    const BasalTickResult first = scheduler.tick(DAY_ZERO + 6 * 3600);

    // Assert
    EXPECT_FLOAT_EQ(first.unitsToDeliver, 0.0f);
    EXPECT_FALSE(first.clockJumpDetected);
    EXPECT_FALSE(first.tbrExpired);

    // Act
    const BasalTickResult second = scheduler.tick(DAY_ZERO + 6 * 3600 + 180);

    // Assert
    EXPECT_NEAR(second.unitsToDeliver, 0.05f, 1e-5f);
    EXPECT_NEAR(scheduler.getAccumulatedUnits(), 0.01f, 1e-4f);

    // Act
    const BasalTickResult third = scheduler.tick(DAY_ZERO + 6 * 3600 + 300);

    // Assert
    EXPECT_NEAR(third.unitsToDeliver, 0.05f, 1e-5f);
    EXPECT_NEAR(scheduler.getAccumulatedUnits(), 0.0f, 1e-4f);
}

TEST(BasalSchedulerTest, DeterministicMidnightRolloverAcrossSegments)
{
    // Arrange
    BasalScheduler scheduler(0.05f, 600);
    ASSERT_TRUE(scheduler.setProfile(makeDayNightProfile()));

    const time_t t2355 = DAY_ZERO + 23 * 3600 + 55 * 60;
    EXPECT_FLOAT_EQ(scheduler.tick(t2355).unitsToDeliver, 0.0f);

    // Act
    const time_t t0005 = DAY_ZERO + 24 * 3600 + 5 * 60;
    const BasalTickResult rollover = scheduler.tick(t0005);

    // Assert
    EXPECT_NEAR(rollover.unitsToDeliver, 0.20f, 1e-4f);
    EXPECT_FALSE(rollover.clockJumpDetected);
    EXPECT_NEAR(scheduler.getScheduledRateAt(t0005), 0.6f, 1e-5f);
}

TEST(BasalSchedulerTest, ZeroSilentCatchUpOnForwardJumpBackwardJumpOrReboot)
{
    // Arrange
    BasalScheduler scheduler(0.05f, 600);
    ASSERT_TRUE(scheduler.setProfile(makeDayNightProfile()));

    const time_t t0 = DAY_ZERO + 8 * 3600;
    EXPECT_FLOAT_EQ(scheduler.tick(t0).unitsToDeliver, 0.0f);

    EXPECT_FLOAT_EQ(scheduler.tick(t0 + 60).unitsToDeliver, 0.0f);
    EXPECT_NEAR(scheduler.getAccumulatedUnits(), 0.02f, 1e-4f);

    // Act
    const BasalTickResult fwdJump = scheduler.tick(t0 + 60 + 7200);

    // Assert
    EXPECT_FLOAT_EQ(fwdJump.unitsToDeliver, 0.0f);
    EXPECT_TRUE(fwdJump.clockJumpDetected);
    EXPECT_FLOAT_EQ(scheduler.getAccumulatedUnits(), 0.0f);

    // Act
    const BasalTickResult backJump = scheduler.tick(t0 + 3600);

    // Assert
    EXPECT_FLOAT_EQ(backJump.unitsToDeliver, 0.0f);
    EXPECT_TRUE(backJump.clockJumpDetected);

    // Act
    scheduler.resetAnchor();
    const BasalTickResult postReset = scheduler.tick(t0 + 5000);

    // Assert
    EXPECT_FLOAT_EQ(postReset.unitsToDeliver, 0.0f);
    EXPECT_FALSE(postReset.clockJumpDetected);
}

TEST(BasalSchedulerTest, RateOnlyTbrWithExpiryCancelAndMaxRateClamping)
{
    // Arrange
    BasalScheduler scheduler(0.05f, 600);
    ASSERT_TRUE(scheduler.setProfile(makeDayNightProfile()));

    const time_t t0 = DAY_ZERO + 10 * 3600; // Scheduled rate = 1.2 U/h
    EXPECT_FLOAT_EQ(scheduler.tick(t0).unitsToDeliver, 0.0f);

    // Act
    // Start 2.4 U/h TBR for 5 minutes (300 s -> 0.20 U)
    ASSERT_TRUE(scheduler.startTbr(2.4f, 5U, t0, 5.0f));

    // Assert
    EXPECT_FLOAT_EQ(scheduler.getEffectiveRateAt(t0 + 60, 5.0f), 2.4f);

    // Lower maxBasalRateUph to 1.0 U/h on tick -> clamps effective rate immediately
    EXPECT_FLOAT_EQ(scheduler.getEffectiveRateAt(t0 + 60, 1.0f), 1.0f);

    // Act
    const BasalTickResult afterExpiry = scheduler.tick(t0 + 600, 5.0f);

    // Assert
    EXPECT_NEAR(afterExpiry.unitsToDeliver, 0.30f, 1e-4f);
    EXPECT_TRUE(afterExpiry.tbrExpired);
    EXPECT_FALSE(scheduler.getTempBasalRate().active);

    // Act
    // Start TBR and test enforceMaxBasalRate() clamping profile and cancelling TBR
    ASSERT_TRUE(scheduler.startTbr(2.0f, 30U, t0 + 600, 5.0f));
    const bool clamped = scheduler.enforceMaxBasalRate(1.0f);

    // Assert
    EXPECT_TRUE(clamped);
    EXPECT_FALSE(scheduler.getTempBasalRate().active);
    EXPECT_FLOAT_EQ(scheduler.getProfile().segments[1].rateUph, 1.0f);
    EXPECT_FLOAT_EQ(scheduler.getProfile().segments[2].rateUph, 1.0f);
    EXPECT_FALSE(scheduler.enforceMaxBasalRate(1.0f)); // Second call makes no changes
    EXPECT_FALSE(scheduler.enforceMaxBasalRate(-1.0f));

    // Act & Assert
    // Bounded carryover refund for PUMP_BUSY
    scheduler.refundUnits(0.15f, 0.20f);
    EXPECT_NEAR(scheduler.getAccumulatedUnits(), 0.15f, 1e-4f);
    scheduler.refundUnits(0.15f, 0.20f);
    EXPECT_NEAR(scheduler.getAccumulatedUnits(), 0.20f, 1e-4f);
    scheduler.refundUnits(-1.0f, 0.20f);
}

TEST(BasalSchedulerTest, RejectsInvalidProfilesAndTbrParameters)
{
    // Arrange
    BasalScheduler scheduler;

    BasalProfile empty{};

    BasalProfile nonMonotonic{};
    nonMonotonic.segmentCount = 2U;
    nonMonotonic.segments[0] = BasalSegment{0U, 1.0f};
    nonMonotonic.segments[1] = BasalSegment{0U, 1.0f};

    BasalProfile exceedsRate{};
    exceedsRate.segmentCount = 1U;
    exceedsRate.segments[0] = BasalSegment{0U, 6.0f};

    // Act & Assert
    EXPECT_FALSE(scheduler.setProfile(empty));
    EXPECT_FALSE(scheduler.setProfile(nonMonotonic));
    EXPECT_FALSE(scheduler.setProfile(exceedsRate, 5.0f));

    EXPECT_FALSE(scheduler.startTbr(-1.0f, 30U, DAY_ZERO, 5.0f));
    EXPECT_FALSE(scheduler.startTbr(std::numeric_limits<float>::quiet_NaN(), 30U, DAY_ZERO, 5.0f));
    EXPECT_FALSE(scheduler.startTbr(1.0f, 0U, DAY_ZERO, 5.0f));
    EXPECT_FALSE(scheduler.startTbr(1.0f, 30U, 0, 5.0f));
    EXPECT_FALSE(scheduler.startTbr(6.0f, 30U, DAY_ZERO, 5.0f));

    EXPECT_FLOAT_EQ(scheduler.tick(0).unitsToDeliver, 0.0f);
    EXPECT_FLOAT_EQ(scheduler.getScheduledRateAt(0), 0.0f);
    EXPECT_FLOAT_EQ(scheduler.getEffectiveRateAt(0), 0.0f);

    EXPECT_FLOAT_EQ(scheduler.tick(DAY_ZERO + 1000).unitsToDeliver, 0.0f);
    EXPECT_FLOAT_EQ(scheduler.tick(DAY_ZERO + 1000).unitsToDeliver, 0.0f);

    // Arrange
    ASSERT_TRUE(scheduler.startTbr(2.0f, 1U, DAY_ZERO + 2000, 5.0f));
    scheduler.resetAnchor();

    // Act
    const BasalTickResult expiredOnFirst = scheduler.tick(DAY_ZERO + 2100);

    // Assert
    EXPECT_TRUE(expiredOnFirst.tbrExpired);
    EXPECT_FLOAT_EQ(expiredOnFirst.unitsToDeliver, 0.0f);

    // Arrange
    ASSERT_TRUE(scheduler.startTbr(2.0f, 1U, DAY_ZERO + 2100, 5.0f));

    // Act
    const BasalTickResult expiredOnJump = scheduler.tick(DAY_ZERO + 5000);

    // Assert
    EXPECT_TRUE(expiredOnJump.clockJumpDetected);
    EXPECT_TRUE(expiredOnJump.tbrExpired);
}

TEST(BasalSchedulerTest, BackwardClockJumpCancelsActiveTbr)
{
    // Arrange
    BasalScheduler scheduler;
    BasalProfile profile{};
    profile.segmentCount = 1U;
    profile.segments[0] = BasalSegment{0U, 0.5f};
    ASSERT_TRUE(scheduler.setProfile(profile));

    const time_t t0 = DAY_ZERO + 86400;
    (void)scheduler.tick(t0);
    ASSERT_TRUE(scheduler.startTbr(3.0f, 120U, t0, 5.0f));
    EXPECT_TRUE(scheduler.isTbrActive());

    // Act
    // Clock jumps back by 1 day: active TBR MUST cancel instead of resurrecting a day later
    const BasalTickResult jumpRes = scheduler.tick(t0 - 86400);

    // Assert
    EXPECT_TRUE(jumpRes.clockJumpDetected);
    EXPECT_TRUE(jumpRes.tbrExpired);
    EXPECT_FALSE(scheduler.isTbrActive());

    // Advancing back to original t0 must run scheduled basal (0.5 U/h), not the canceled 3.0 U/h TBR
    EXPECT_FLOAT_EQ(scheduler.getEffectiveRateAt(t0 + 60, 5.0f), 0.5f);
}

TEST(BasalSchedulerTest, ZeroRateTbrStartingBetweenTicksPreventsOldRateDelivery)
{
    // Arrange
    BasalScheduler scheduler;
    BasalProfile profile{};
    profile.segmentCount = 1U;
    profile.segments[0] = BasalSegment{0U, 3.0f};
    ASSERT_TRUE(scheduler.setProfile(profile));
    const time_t anchorTs = DAY_ZERO + 8 * 3600;
    (void)scheduler.tick(anchorTs);

    // Act
    // Start 0 U/h TBR 1 second after anchor, then tick at +60 s
    ASSERT_TRUE(scheduler.startTbr(0.0f, 30U, anchorTs + 1, 5.0f));
    const BasalTickResult result = scheduler.tick(anchorTs + 60, 5.0f);

    // Assert
    // Only 1 s accrued at 3 U/h (0.00083 U < 0.05 U step), so nothing is delivered
    EXPECT_FLOAT_EQ(result.unitsToDeliver, 0.0f);
    EXPECT_LT(scheduler.getAccumulatedUnits(), 0.01f);
}

namespace
{
    /// 1.2 U/h from 02:00 to 03:00, otherwise 0.6 U/h
    BasalProfile makeNightHourProfile()
    {
        BasalProfile profile{};
        profile.segmentCount = 3U;
        profile.segments[0] = BasalSegment{0U, 0.6f};
        profile.segments[1] = BasalSegment{120U, 1.2f};
        profile.segments[2] = BasalSegment{180U, 0.6f};
        return profile;
    }

    /// Run the scheduler every minute and add up what it delivers.
    float deliverBetween(BasalScheduler &scheduler, time_t from, time_t until)
    {
        float total = 0.0f;
        (void)scheduler.tick(from);
        for (time_t now = from + 60; now <= until; now += 60)
        {
            const BasalTickResult result = scheduler.tick(now);
            EXPECT_FALSE(result.clockJumpDetected);
            total += result.unitsToDeliver;
        }
        return total + scheduler.getAccumulatedUnits();
    }

    constexpr time_t SPRING_CHANGE = 1806195600; // 2027-03-28 01:00 UTC, Amsterdam 02:00 -> 03:00
    constexpr time_t AUTUMN_CHANGE = 1824944400; // 2027-10-31 01:00 UTC, Amsterdam 03:00 -> 02:00
} // namespace

TEST(BasalSchedulerTest, schedule_Should_FollowLocalTime)
{
    // Arrange
    BasalScheduler scheduler(0.05f, 600);
    ASSERT_TRUE(scheduler.setProfile(makeNightHourProfile()));
    const time_t summerNight = 1814572800; // 2027-07-03 00:00 UTC, Amsterdam 02:00

    // Act
    scheduler.setTimeZone(placeSetting("Europe/Amsterdam").zone());

    // Assert
    EXPECT_FLOAT_EQ(scheduler.getScheduledRateAt(summerNight - 1), 0.6f);
    EXPECT_FLOAT_EQ(scheduler.getScheduledRateAt(summerNight), 1.2f);
    EXPECT_FLOAT_EQ(scheduler.getScheduledRateAt(summerNight + 3600), 0.6f);

    // Act
    scheduler.setTimeZone(placeSetting("America/New_York").zone());

    // Assert
    EXPECT_FLOAT_EQ(scheduler.getScheduledRateAt(summerNight), 0.6f);
    EXPECT_FLOAT_EQ(scheduler.getScheduledRateAt(summerNight + 6 * 3600), 1.2f);
}

TEST(BasalSchedulerTest, schedule_Should_SkipTheMissingHour_When_DstStarts)
{
    // Arrange
    BasalScheduler scheduler(0.05f, 600);
    ASSERT_TRUE(scheduler.setProfile(makeNightHourProfile()));
    scheduler.setTimeZone(placeSetting("Europe/Amsterdam").zone());

    // Act
    const float delivered = deliverBetween(scheduler, SPRING_CHANGE - 7200, SPRING_CHANGE + 7200);

    // Assert
    EXPECT_NEAR(delivered, 4 * 0.6f, 1e-3f); // Four real hours, none of them between 02:00 and 03:00
}

TEST(BasalSchedulerTest, schedule_Should_RunTheDoubleHourTwice_When_DstEnds)
{
    // Arrange
    BasalScheduler scheduler(0.05f, 600);
    ASSERT_TRUE(scheduler.setProfile(makeNightHourProfile()));
    scheduler.setTimeZone(placeSetting("Europe/Amsterdam").zone());

    // Act
    const float delivered = deliverBetween(scheduler, AUTUMN_CHANGE - 7200, AUTUMN_CHANGE + 7200);

    // Assert
    EXPECT_NEAR(delivered, 2 * 1.2f + 2 * 0.6f, 1e-3f);
}

TEST(BasalSchedulerTest, tick_Should_SplitAtTheChange_When_DstStartsBetweenTicks)
{
    // Arrange
    BasalScheduler scheduler(1.0f, 600);
    BasalProfile profile{};
    profile.segmentCount = 2U;
    profile.segments[0] = BasalSegment{0U, 0.6f};
    profile.segments[1] = BasalSegment{180U, 6.0f};
    ASSERT_TRUE(scheduler.setProfile(profile));
    scheduler.setTimeZone(placeSetting("Europe/Amsterdam").zone());

    // Act
    (void)scheduler.tick(SPRING_CHANGE - 300);
    (void)scheduler.tick(SPRING_CHANGE + 300);

    // Assert
    EXPECT_NEAR(scheduler.getAccumulatedUnits(), 0.05f + 0.5f, 1e-4f);
}

TEST(BasalSchedulerTest, tempBasal_Should_KeepItsDuration_When_DstOrTheTimeZoneChanges)
{
    for (const time_t change : {SPRING_CHANGE, AUTUMN_CHANGE})
    {
        // Arrange
        BasalScheduler scheduler(0.05f, 600);
        ASSERT_TRUE(scheduler.setProfile(makeNightHourProfile()));
        scheduler.setTimeZone(placeSetting("Europe/Amsterdam").zone());
        ASSERT_TRUE(scheduler.startTbr(3.0f, 60U, change - 1800));

        // Act
        const float untilChange = deliverBetween(scheduler, change - 1800, change);
        scheduler.setTimeZone(placeSetting("Asia/Tokyo").zone());

        // Assert
        EXPECT_NEAR(untilChange, 1.5f, 1e-3f);
        EXPECT_FLOAT_EQ(scheduler.getEffectiveRateAt(change + 1799), 3.0f);
        EXPECT_FLOAT_EQ(scheduler.getEffectiveRateAt(change + 1800), 0.6f);
    }
}

TEST(BasalSchedulerTest, changeTimeZone_Should_KeepTheFractionAndReportAnExpiredTbrOnce)
{
    // Arrange
    constexpr time_t START = 1700006400;
    BasalScheduler scheduler(0.05f);
    (void)scheduler.tick(START);
    ASSERT_TRUE(scheduler.startTbr(1.2f, 1U, START, 10.0f));

    // Act: the TBR ends 30 s before the change
    ASSERT_TRUE(scheduler.changeTimeZone(TimeZone{60}, START + 90, 10.0f, 90));

    // Assert
    EXPECT_FALSE(scheduler.isTbrActive());
    EXPECT_NEAR(scheduler.getAccumulatedUnits(), 0.02f, 1e-5f);
    EXPECT_TRUE(scheduler.tick(START + 90, 10.0f).tbrExpired);
    EXPECT_FALSE(scheduler.tick(START + 120, 10.0f).tbrExpired);
}

TEST(BasalSchedulerTest, quantizationResidual_Should_EliminateCumulativeBasalDrift)
{
    // Arrange: 1.0 U/h over 4 hours = 4.00 U total; simulate motor always under-stepping by 0.002 U per 0.05 U pulse
    constexpr time_t START = 1700006400;
    BasalScheduler scheduler(0.05f);
    BasalProfile profile{};
    profile.segmentCount = 1U;
    profile.segments[0] = BasalSegment{0U, 1.0f};
    ASSERT_TRUE(scheduler.setProfile(profile));
    (void)scheduler.tick(START);

    // Act: 480 ticks of 30 s (= 4 hours)
    float actualTotal = 0.0f;
    for (int i = 1; i <= 480; ++i)
    {
        const BasalTickResult res = scheduler.tick(START + i * 30);
        if (res.unitsToDeliver > 0.0f)
        {
            const float quantized = res.unitsToDeliver - 0.002f;
            actualTotal += quantized;
            scheduler.applyQuantizationResidual(res.unitsToDeliver - quantized);
        }
    }

    // Assert: delivered total stays within 1 step (0.05 U) of 4.00 U instead of drifting down by 0.16 U (to 3.84 U)
    EXPECT_NEAR(actualTotal, 4.00f, 0.05f);
    EXPECT_GT(actualTotal, 3.95f);
}

TEST(BasalSchedulerTest, changeTimeZone_Should_LeaveAClockJumpToTheNextTick)
{
    constexpr time_t START = 1700006400;
    BasalScheduler scheduler(0.05f);
    EXPECT_FALSE(scheduler.changeTimeZone(TimeZone{60}, START, 10.0f, -1)); // Not started
    (void)scheduler.tick(START);

    EXPECT_FALSE(scheduler.changeTimeZone(TimeZone{0}, START - 5, 10.0f, -1));
    EXPECT_FALSE(scheduler.changeTimeZone(TimeZone{60}, START + 7200, 10.0f, -1));

    EXPECT_TRUE(scheduler.tick(START + 7200, 10.0f).clockJumpDetected);
}

TEST(BasalSchedulerTest, tick_Should_DeliverStepsOnce_When_AZoneWasSavedInTheSameSecond)
{
    // Arrange: 3 U/h is one step of 0.05 U per minute
    constexpr time_t START = 1700006400;
    BasalScheduler scheduler(0.05f);
    BasalProfile profile{};
    profile.segmentCount = 1U;
    profile.segments[0] = BasalSegment{0U, 3.0f};
    ASSERT_TRUE(scheduler.setProfile(profile));
    (void)scheduler.tick(START);

    for (int minute = 1; minute <= 4; ++minute)
    {
        // Act: the same zone again, as when only the phone setting changes
        const time_t now = START + minute * 60;
        ASSERT_TRUE(scheduler.changeTimeZone(TimeZone{}, now, 10.0f, 60));

        // Assert
        EXPECT_NEAR(scheduler.tick(now, 10.0f, 0).unitsToDeliver, 0.05f, 1e-5f);
        EXPECT_FLOAT_EQ(scheduler.tick(now, 10.0f, 0).unitsToDeliver, 0.0f);
    }
}
