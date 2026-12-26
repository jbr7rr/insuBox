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
