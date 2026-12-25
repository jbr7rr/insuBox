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
    BasalScheduler scheduler(0.05f, 600);
    ASSERT_TRUE(scheduler.setProfile(makeDayNightProfile()));

    // First tick at 06:00 anchors only -> 0 U delivered
    const BasalTickResult first = scheduler.tick(DAY_ZERO + 6 * 3600);
    EXPECT_FLOAT_EQ(first.unitsToDeliver, 0.0f);
    EXPECT_FALSE(first.clockJumpDetected);
    EXPECT_FALSE(first.tbrExpired);

    // Advance 3 minutes (180 s) at 1.2 U/h -> 1.2 * (180/3600) = 0.06 U -> delivers 0.05 U, keeps 0.01 U
    const BasalTickResult second = scheduler.tick(DAY_ZERO + 6 * 3600 + 180);
    EXPECT_NEAR(second.unitsToDeliver, 0.05f, 1e-5f);
    EXPECT_NEAR(scheduler.getAccumulatedUnits(), 0.01f, 1e-4f);

    // Advance 2 minutes (120 s) -> +0.04 U -> total 0.05 U -> delivers 0.05 U
    const BasalTickResult third = scheduler.tick(DAY_ZERO + 6 * 3600 + 300);
    EXPECT_NEAR(third.unitsToDeliver, 0.05f, 1e-5f);
    EXPECT_NEAR(scheduler.getAccumulatedUnits(), 0.0f, 1e-4f);
}

TEST(BasalSchedulerTest, DeterministicMidnightRolloverAcrossSegments)
{
    BasalScheduler scheduler(0.05f, 600);
    ASSERT_TRUE(scheduler.setProfile(makeDayNightProfile()));

    // Anchor at 23:55 (5 min before midnight, rate = 1.8 U/h -> 0.15 U for 5 min)
    const time_t t2355 = DAY_ZERO + 23 * 3600 + 55 * 60;
    EXPECT_FLOAT_EQ(scheduler.tick(t2355).unitsToDeliver, 0.0f);

    // Tick at 00:05 next day (5 min at 1.8 U/h = 0.15 U + 5 min at 0.6 U/h = 0.05 U => exact 0.20 U)
    const time_t t0005 = DAY_ZERO + 24 * 3600 + 5 * 60;
    const BasalTickResult rollover = scheduler.tick(t0005);
    EXPECT_NEAR(rollover.unitsToDeliver, 0.20f, 1e-4f);
    EXPECT_FALSE(rollover.clockJumpDetected);
    EXPECT_NEAR(scheduler.getScheduledRateAt(t0005), 0.6f, 1e-5f);
}

TEST(BasalSchedulerTest, ZeroSilentCatchUpOnForwardJumpBackwardJumpOrReboot)
{
    BasalScheduler scheduler(0.05f, 600);
    ASSERT_TRUE(scheduler.setProfile(makeDayNightProfile()));

    const time_t t0 = DAY_ZERO + 8 * 3600;
    EXPECT_FLOAT_EQ(scheduler.tick(t0).unitsToDeliver, 0.0f);

    // Accumulate 0.02 U (60 s at 1.2 U/h)
    EXPECT_FLOAT_EQ(scheduler.tick(t0 + 60).unitsToDeliver, 0.0f);
    EXPECT_NEAR(scheduler.getAccumulatedUnits(), 0.02f, 1e-4f);

    // Forward jump of 2 hours (> 600 s): zero catch-up bolus, accumulator reset
    const BasalTickResult fwdJump = scheduler.tick(t0 + 60 + 7200);
    EXPECT_FLOAT_EQ(fwdJump.unitsToDeliver, 0.0f);
    EXPECT_TRUE(fwdJump.clockJumpDetected);
    EXPECT_FLOAT_EQ(scheduler.getAccumulatedUnits(), 0.0f);

    // Backward jump: zero catch-up bolus, clock jump flagged
    const BasalTickResult backJump = scheduler.tick(t0 + 3600);
    EXPECT_FLOAT_EQ(backJump.unitsToDeliver, 0.0f);
    EXPECT_TRUE(backJump.clockJumpDetected);

    // Explicit resetAnchor() (reboot/pause) also guarantees zero catch-up
    scheduler.resetAnchor();
    const BasalTickResult postReset = scheduler.tick(t0 + 5000);
    EXPECT_FLOAT_EQ(postReset.unitsToDeliver, 0.0f);
    EXPECT_FALSE(postReset.clockJumpDetected);
}

TEST(BasalSchedulerTest, AbsoluteAndPercentageTbrWithExpiryAndCancel)
{
    BasalScheduler scheduler(0.05f, 600);
    ASSERT_TRUE(scheduler.setProfile(makeDayNightProfile()));

    const time_t t0 = DAY_ZERO + 10 * 3600; // Scheduled rate = 1.2 U/h
    EXPECT_FLOAT_EQ(scheduler.tick(t0).unitsToDeliver, 0.0f);

    // Start 2.4 U/h absolute TBR for 5 minutes (300 s -> 0.20 U)
    ASSERT_TRUE(scheduler.startAbsoluteTbr(2.4f, 5U, t0, 5.0f));
    EXPECT_FLOAT_EQ(scheduler.getEffectiveRateAt(t0 + 60), 2.4f);

    // Tick 10 minutes later: first 5 min at 2.4 U/h (0.20 U) + next 5 min back at 1.2 U/h (0.10 U) = 0.30 U
    const BasalTickResult afterExpiry = scheduler.tick(t0 + 600);
    EXPECT_NEAR(afterExpiry.unitsToDeliver, 0.30f, 1e-4f);
    EXPECT_TRUE(afterExpiry.tbrExpired);
    EXPECT_FALSE(scheduler.getTempBasalRate().active);

    // Percentage TBR: 150% of 1.2 U/h = 1.8 U/h for 10 min
    ASSERT_TRUE(scheduler.startPercentageTbr(150U, 10U, t0 + 600, 5.0f));
    EXPECT_NEAR(scheduler.getEffectiveRateAt(t0 + 660), 1.8f, 1e-4f);

    // Cancel TBR early
    scheduler.cancelTbr();
    EXPECT_FALSE(scheduler.getTempBasalRate().active);
    EXPECT_NEAR(scheduler.getEffectiveRateAt(t0 + 660), 1.2f, 1e-4f);
}

TEST(BasalSchedulerTest, RejectsInvalidProfilesAndTbrParameters)
{
    BasalScheduler scheduler;

    BasalProfile empty{};
    EXPECT_FALSE(scheduler.setProfile(empty));

    BasalProfile nonMonotonic{};
    nonMonotonic.segmentCount = 2U;
    nonMonotonic.segments[0] = BasalSegment{0U, 1.0f};
    nonMonotonic.segments[1] = BasalSegment{0U, 1.0f};
    EXPECT_FALSE(scheduler.setProfile(nonMonotonic));

    BasalProfile exceedsRate{};
    exceedsRate.segmentCount = 1U;
    exceedsRate.segments[0] = BasalSegment{0U, 6.0f};
    EXPECT_FALSE(scheduler.setProfile(exceedsRate, 5.0f));

    EXPECT_FALSE(scheduler.startAbsoluteTbr(-1.0f, 30U, DAY_ZERO, 5.0f));
    EXPECT_FALSE(scheduler.startAbsoluteTbr(std::numeric_limits<float>::quiet_NaN(), 30U, DAY_ZERO, 5.0f));
    EXPECT_FALSE(scheduler.startAbsoluteTbr(1.0f, 0U, DAY_ZERO, 5.0f));
    EXPECT_FALSE(scheduler.startAbsoluteTbr(1.0f, 30U, 0, 5.0f));

    ASSERT_TRUE(scheduler.setProfile(makeDayNightProfile()));
    // 500% of 1.2 U/h = 6.0 U/h > 5.0 U/h max
    EXPECT_FALSE(scheduler.startPercentageTbr(500U, 30U, DAY_ZERO + 8 * 3600, 5.0f));
    EXPECT_FALSE(scheduler.startPercentageTbr(600U, 30U, DAY_ZERO + 8 * 3600, 5.0f));
    EXPECT_FALSE(scheduler.startPercentageTbr(100U, 0U, DAY_ZERO + 8 * 3600, 5.0f));

    // Invalid tick timestamp returns zero
    EXPECT_FLOAT_EQ(scheduler.tick(0).unitsToDeliver, 0.0f);
    EXPECT_FLOAT_EQ(scheduler.getScheduledRateAt(0), 0.0f);
    EXPECT_FLOAT_EQ(scheduler.getEffectiveRateAt(0), 0.0f);

    // Same-timestamp tick (dt == 0) is a no-op
    EXPECT_FLOAT_EQ(scheduler.tick(DAY_ZERO + 1000).unitsToDeliver, 0.0f);
    EXPECT_FLOAT_EQ(scheduler.tick(DAY_ZERO + 1000).unitsToDeliver, 0.0f);

    // TBR expiry during first tick after anchor reset & during clock jump
    ASSERT_TRUE(scheduler.startAbsoluteTbr(2.0f, 1U, DAY_ZERO + 2000, 5.0f));
    scheduler.resetAnchor();
    const BasalTickResult expiredOnFirst = scheduler.tick(DAY_ZERO + 2100);
    EXPECT_TRUE(expiredOnFirst.tbrExpired);
    EXPECT_FLOAT_EQ(expiredOnFirst.unitsToDeliver, 0.0f);

    ASSERT_TRUE(scheduler.startAbsoluteTbr(2.0f, 1U, DAY_ZERO + 2100, 5.0f));
    const BasalTickResult expiredOnJump = scheduler.tick(DAY_ZERO + 5000);
    EXPECT_TRUE(expiredOnJump.clockJumpDetected);
    EXPECT_TRUE(expiredOnJump.tbrExpired);
}
