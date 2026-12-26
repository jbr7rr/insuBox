#include "mocks/FakeClock.h"
#include "mocks/InMemoryStorage.h"
#include <gtest/gtest.h>
#include <pump/DeliveryLedger.h>
#include <pump/SafetySupervisor.h>

#include <limits>

namespace
{
    class SafetySupervisorTest : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            ASSERT_EQ(mLedger.init(), 0);
            mSupervisor.setReservoirState(true, true, 100.0f);
            mSupervisor.setPrimed(true);
        }

        FakeClock mClock{1700000000};
        InMemoryStorage mStorage;
        DeliveryLedger mLedger{mStorage};
        SafetySupervisor mSupervisor{mClock, mLedger};
    };
} // namespace

TEST_F(SafetySupervisorTest, AllowsValidBolusBasalAndNormalIdleTimeWithoutClockJump)
{
    EXPECT_TRUE(mSupervisor.evaluateBolus(2.5f, mClock.now()).allowed);
    EXPECT_TRUE(mSupervisor.evaluateBasalMicroBolus(0.05f, mClock.now()).allowed);

    // Waiting 2 hours between boluses advances both wall clock and uptime -> NOT a clock jump
    mClock.advance(7200);
    EXPECT_TRUE(mSupervisor.evaluateBolus(1.0f, mClock.now()).allowed);
    EXPECT_FALSE(mSupervisor.isClockJumpLatched());
}

TEST_F(SafetySupervisorTest, RejectsInvalidNumericAndTimestampInputs)
{
    EXPECT_EQ(mSupervisor.evaluateBolus(0.0f, mClock.now()).reason, SafetyRejectReason::INVALID_INPUT);
    EXPECT_EQ(mSupervisor.evaluateBolus(-1.0f, mClock.now()).reason, SafetyRejectReason::INVALID_INPUT);
    EXPECT_EQ(mSupervisor.evaluateBolus(std::numeric_limits<float>::quiet_NaN(), mClock.now()).reason,
              SafetyRejectReason::INVALID_INPUT);
    EXPECT_EQ(mSupervisor.evaluateBolus(std::numeric_limits<float>::infinity(), mClock.now()).reason,
              SafetyRejectReason::INVALID_INPUT);
    EXPECT_EQ(mSupervisor.evaluateBolus(1.0f, -1).reason, SafetyRejectReason::INVALID_INPUT);

    mClock.set(0);
    const SafetyDecision badClock = mSupervisor.evaluateBolus(1.0f, 100);
    EXPECT_FALSE(badClock.allowed);
    EXPECT_EQ(badClock.reason, SafetyRejectReason::INVALID_INPUT);
    EXPECT_EQ(badClock.annunciation, AnnunciationType::DATE_TIME_ISSUE);
}

TEST_F(SafetySupervisorTest, EnforcesMaxSingleBolusAndMaxHourlyDelivery)
{
    SafetyLimits limits{};
    limits.maxSingleBolusUnits = 5.0f;
    limits.maxHourlyDeliveryUnits = 8.0f;
    ASSERT_TRUE(mSupervisor.setLimits(limits));

    const SafetyDecision tooBig = mSupervisor.evaluateBolus(5.5f, mClock.now());
    EXPECT_FALSE(tooBig.allowed);
    EXPECT_EQ(tooBig.reason, SafetyRejectReason::EXCEEDS_MAX_SINGLE_BOLUS);
    EXPECT_EQ(tooBig.annunciation, AnnunciationType::MAX_DELIVERY);

    ASSERT_EQ(mLedger.beginDelivery(DeliveryKind::BOLUS, 5.0f, 100.0f, mClock.now()), 0);
    ASSERT_EQ(mLedger.commitDelivery(5.0f, 95.0f, false, mClock.now()), 0);
    mSupervisor.setReservoirState(true, true, 95.0f);

    const SafetyDecision hourlyExceeded = mSupervisor.evaluateBolus(3.5f, mClock.now());
    EXPECT_FALSE(hourlyExceeded.allowed);
    EXPECT_EQ(hourlyExceeded.reason, SafetyRejectReason::EXCEEDS_MAX_HOURLY_DELIVERY);
    EXPECT_EQ(hourlyExceeded.annunciation, AnnunciationType::MAX_DELIVERY);

    // Advance 65 minutes normally: hourly window clears so a 5.0 U bolus is allowed again
    mClock.advance(3900);
    EXPECT_TRUE(mSupervisor.evaluateBolus(5.0f, mClock.now()).allowed);
}

TEST_F(SafetySupervisorTest, EnforcesReservoirAttachedPrimedAndVolumeChecks)
{
    mSupervisor.setReservoirState(true, true, 1.0f);
    const SafetyDecision lowRes = mSupervisor.evaluateBolus(2.0f, mClock.now());
    EXPECT_EQ(lowRes.reason, SafetyRejectReason::INSUFFICIENT_RESERVOIR);
    EXPECT_EQ(lowRes.annunciation, AnnunciationType::RESERVOIR_EMPTY);

    mSupervisor.setReservoirState(true, false, 0.0f);
    EXPECT_EQ(mSupervisor.evaluateBolus(0.5f, mClock.now()).reason, SafetyRejectReason::INSUFFICIENT_RESERVOIR);

    mSupervisor.setReservoirState(true, true, 100.0f);
    mSupervisor.setPrimed(false);
    const SafetyDecision notPrimed = mSupervisor.evaluateBolus(1.0f, mClock.now());
    EXPECT_EQ(notPrimed.reason, SafetyRejectReason::NOT_PRIMED);
    EXPECT_EQ(notPrimed.annunciation, AnnunciationType::PRIMING_ISSUE);

    mSupervisor.setPrimed(true);
    mSupervisor.setReservoirState(false, false, 0.0f);
    EXPECT_FALSE(mSupervisor.isPrimed());
    EXPECT_EQ(mSupervisor.evaluateBolus(1.0f, mClock.now()).reason, SafetyRejectReason::RESERVOIR_DETACHED);
    EXPECT_EQ(mSupervisor.evaluatePrime().reason, SafetyRejectReason::RESERVOIR_DETACHED);

    mSupervisor.setPrimed(true);
    EXPECT_FALSE(mSupervisor.isPrimed());
}

TEST_F(SafetySupervisorTest, EnforcesActiveModeMutexAndFaultLockoutAndStopAlwaysAllowed)
{
    mSupervisor.setActiveMode(PumpActiveMode::DELIVERING_BOLUS);
    EXPECT_EQ(mSupervisor.evaluateBolus(1.0f, mClock.now()).reason, SafetyRejectReason::PUMP_BUSY);
    EXPECT_EQ(mSupervisor.evaluatePrime().reason, SafetyRejectReason::PUMP_BUSY);
    EXPECT_EQ(mSupervisor.evaluateRetract().reason, SafetyRejectReason::PUMP_BUSY);
    EXPECT_TRUE(mSupervisor.evaluateStop().allowed);

    mSupervisor.setActiveMode(PumpActiveMode::IDLE);
    EXPECT_TRUE(mSupervisor.evaluatePrime().allowed);
    EXPECT_TRUE(mSupervisor.evaluateRetract().allowed);

    mSupervisor.setFaultLockout(true);
    EXPECT_TRUE(mSupervisor.isFaulted());
    mSupervisor.setActiveMode(PumpActiveMode::IDLE);
    EXPECT_TRUE(mSupervisor.isFaulted());

    EXPECT_EQ(mSupervisor.evaluateBolus(1.0f, mClock.now()).reason, SafetyRejectReason::FAULT_LOCKOUT);
    EXPECT_EQ(mSupervisor.evaluatePrime().reason, SafetyRejectReason::FAULT_LOCKOUT);
    EXPECT_EQ(mSupervisor.evaluateRetract().reason, SafetyRejectReason::FAULT_LOCKOUT);
    EXPECT_EQ(mSupervisor.evaluateTempBasal(1.0f, 30U, mClock.now()).reason, SafetyRejectReason::FAULT_LOCKOUT);
    EXPECT_TRUE(mSupervisor.evaluateStop().allowed);

    mSupervisor.setFaultLockout(false);
    EXPECT_FALSE(mSupervisor.isFaulted());
    EXPECT_TRUE(mSupervisor.evaluateBolus(1.0f, mClock.now()).allowed);
}

TEST_F(SafetySupervisorTest, EnforcesUsbWearInterlock)
{
    mSupervisor.setUsbConnected(true);
    EXPECT_TRUE(mSupervisor.isUsbConnected());

    const SafetyDecision bolus = mSupervisor.evaluateBolus(1.0f, mClock.now());
    EXPECT_FALSE(bolus.allowed);
    EXPECT_EQ(bolus.reason, SafetyRejectReason::USB_WEAR_INTERLOCK);
    EXPECT_EQ(bolus.annunciation, AnnunciationType::SYSTEM_ISSUE);

    EXPECT_EQ(mSupervisor.evaluateBasalMicroBolus(0.05f, mClock.now()).reason, SafetyRejectReason::USB_WEAR_INTERLOCK);
    EXPECT_EQ(mSupervisor.evaluateTempBasal(1.0f, 30U, mClock.now()).reason, SafetyRejectReason::USB_WEAR_INTERLOCK);
    EXPECT_EQ(mSupervisor.evaluatePrime().reason, SafetyRejectReason::USB_WEAR_INTERLOCK);

    EXPECT_TRUE(mSupervisor.evaluateStop().allowed);
    EXPECT_TRUE(mSupervisor.evaluateRetract().allowed);

    mSupervisor.setUsbConnected(false);
    EXPECT_TRUE(mSupervisor.evaluateBolus(1.0f, mClock.now()).allowed);
}

TEST_F(SafetySupervisorTest, DetectsWallClockJumpsAndPostRebootUnsyncedClock)
{
    // Seeded minimum timestamp blocks post-reboot 1970 epoch clock until synced
    mSupervisor.seedMinValidTimestamp(1700000500);
    mSupervisor.seedMinValidTimestamp(1700000100); // Lower seed is ignored
    EXPECT_EQ(mSupervisor.evaluateBolus(1.0f, mClock.now()).reason, SafetyRejectReason::CLOCK_JUMP);

    mClock.set(1700000600);
    ASSERT_TRUE(mSupervisor.evaluateBolus(1.0f, mClock.now()).allowed);

    // Wall clock jumps +3600s without uptime advancing -> CLOCK_JUMP latched
    mClock.jumpWallClock(3600);
    const SafetyDecision jump = mSupervisor.evaluateBolus(1.0f, mClock.now());
    EXPECT_FALSE(jump.allowed);
    EXPECT_EQ(jump.reason, SafetyRejectReason::CLOCK_JUMP);
    EXPECT_EQ(jump.annunciation, AnnunciationType::DATE_TIME_ISSUE);
    EXPECT_TRUE(mSupervisor.isClockJumpLatched());

    EXPECT_EQ(mSupervisor.evaluateBolus(1.0f, mClock.now()).reason, SafetyRejectReason::CLOCK_JUMP);
    EXPECT_FALSE(mSupervisor.acknowledgeClockJump(0));
    ASSERT_TRUE(mSupervisor.acknowledgeClockJump(mClock.now()));
    EXPECT_FALSE(mSupervisor.isClockJumpLatched());
    EXPECT_TRUE(mSupervisor.evaluateBolus(1.0f, mClock.now()).allowed);

    // Small backward CTS/NTP drift (<= 60s) is tolerated without latching
    mClock.jumpWallClock(-10);
    EXPECT_TRUE(mSupervisor.evaluateBolus(1.0f, mClock.now()).allowed);
    EXPECT_FALSE(mSupervisor.isClockJumpLatched());

    // Larger backward jump (> 60s) latches CLOCK_JUMP
    mClock.jumpWallClock(-120);
    EXPECT_EQ(mSupervisor.evaluateBolus(1.0f, mClock.now()).reason, SafetyRejectReason::CLOCK_JUMP);
    EXPECT_TRUE(mSupervisor.isClockJumpLatched());
    ASSERT_TRUE(mSupervisor.acknowledgeClockJump(mClock.now()));
    EXPECT_FALSE(mSupervisor.isClockJumpLatched());
    EXPECT_TRUE(mSupervisor.evaluateBolus(1.0f, mClock.now()).allowed);
}

TEST_F(SafetySupervisorTest, ValidatesTempBasalAndBasalProfilesAndLimits)
{
    SafetyLimits limits{};
    limits.maxBasalRateUph = 3.0f;
    ASSERT_TRUE(mSupervisor.setLimits(limits));

    EXPECT_TRUE(mSupervisor.evaluateTempBasal(2.5f, 60U, mClock.now()).allowed);
    EXPECT_EQ(mSupervisor.evaluateTempBasal(3.5f, 60U, mClock.now()).reason,
              SafetyRejectReason::EXCEEDS_MAX_BASAL_RATE);
    EXPECT_EQ(mSupervisor.evaluateTempBasal(-0.1f, 60U, mClock.now()).reason, SafetyRejectReason::INVALID_INPUT);
    EXPECT_EQ(mSupervisor.evaluateTempBasal(1.0f, 0U, mClock.now()).reason, SafetyRejectReason::INVALID_INPUT);
    EXPECT_EQ(mSupervisor.evaluateTempBasal(1.0f, 1500U, mClock.now()).reason, SafetyRejectReason::INVALID_INPUT);

    BasalProfile valid{};
    valid.segmentCount = 2U;
    valid.segments[0] = BasalSegment{0U, 1.0f};
    valid.segments[1] = BasalSegment{600U, 2.5f};
    EXPECT_TRUE(mSupervisor.evaluateBasalProfile(valid).allowed);

    BasalProfile exceedsMax = valid;
    exceedsMax.segments[1].rateUph = 4.0f;
    EXPECT_EQ(mSupervisor.evaluateBasalProfile(exceedsMax).reason, SafetyRejectReason::EXCEEDS_MAX_BASAL_RATE);

    BasalProfile invalidStruct{};
    invalidStruct.segmentCount = 1U;
    invalidStruct.segments[0] = BasalSegment{60U, 1.0f};
    EXPECT_EQ(mSupervisor.evaluateBasalProfile(invalidStruct).reason, SafetyRejectReason::INVALID_INPUT);

    SafetyLimits badLimits{};
    badLimits.maxHourlyDeliveryUnits = -5.0f;
    EXPECT_FALSE(mSupervisor.setLimits(badLimits));
}

TEST_F(SafetySupervisorTest, CoversRemainingBranchesForBasalMicroBolusTbrAndProfile)
{
    SafetyLimits limits{};
    limits.maxSingleBolusUnits = 2.0f;
    limits.maxBasalRateUph = 3.0f;
    ASSERT_TRUE(mSupervisor.setLimits(limits));

    EXPECT_EQ(mSupervisor.evaluateBasalMicroBolus(2.5f, mClock.now()).reason,
              SafetyRejectReason::EXCEEDS_MAX_SINGLE_BOLUS);

    EXPECT_EQ(mSupervisor.evaluateTempBasal(std::numeric_limits<float>::quiet_NaN(), 30U, mClock.now()).reason,
              SafetyRejectReason::INVALID_INPUT);
    EXPECT_EQ(mSupervisor.evaluateTempBasal(1.0f, 30U, 0).reason, SafetyRejectReason::INVALID_INPUT);

    mSupervisor.setPrimed(false);
    EXPECT_EQ(mSupervisor.evaluateTempBasal(1.0f, 30U, mClock.now()).reason, SafetyRejectReason::NOT_PRIMED);

    mSupervisor.setReservoirState(false, false, -1.0f);
    EXPECT_EQ(mSupervisor.evaluateTempBasal(1.0f, 30U, mClock.now()).reason, SafetyRejectReason::RESERVOIR_DETACHED);

    mSupervisor.setReservoirState(true, true, -5.0f);
    EXPECT_FALSE(mSupervisor.isReservoirLevelKnown());
    mSupervisor.setReservoirState(true, true, std::numeric_limits<float>::quiet_NaN());
    EXPECT_FALSE(mSupervisor.isReservoirLevelKnown());

    mSupervisor.setFaultLockout(false);
    mSupervisor.setFaultLockout(true);
    mSupervisor.setActiveMode(PumpActiveMode::FAULT_LOCKOUT);
    mSupervisor.setFaultLockout(false);

    BasalProfile emptyProfile{};
    emptyProfile.segmentCount = 0U;
    EXPECT_EQ(mSupervisor.evaluateBasalProfile(emptyProfile).reason, SafetyRejectReason::INVALID_INPUT);

    BasalProfile oversizedProfile{};
    oversizedProfile.segmentCount = BasalProfile::MAX_SEGMENTS + 1U;
    EXPECT_EQ(mSupervisor.evaluateBasalProfile(oversizedProfile).reason, SafetyRejectReason::INVALID_INPUT);

    // Explicitly cover small backward drift allowed and larger backward jump latched on fresh supervisor
    InMemoryStorage freshStorage;
    DeliveryLedger freshLedger(freshStorage);
    ASSERT_EQ(freshLedger.init(), 0);
    FakeClock backClock{1700000000, 100};
    SafetySupervisor freshSup(backClock, freshLedger);
    freshSup.setReservoirState(true, true, 50.0f);
    freshSup.setPrimed(true);
    ASSERT_TRUE(freshSup.evaluateBolus(1.0f, backClock.now()).allowed);
    backClock.jumpWallClock(-5);
    EXPECT_TRUE(freshSup.evaluateBolus(1.0f, backClock.now()).allowed);
    backClock.jumpWallClock(-120);
    EXPECT_EQ(freshSup.evaluateBolus(1.0f, backClock.now()).reason, SafetyRejectReason::CLOCK_JUMP);
}

TEST_F(SafetySupervisorTest, BackwardClockCorrectionAcknowledgeAllowsDeliveryAndCountsFutureRecords)
{
    // Deliver 10 U while clock is 1 hour ahead
    const time_t aheadTime = mClock.now() + 3600;
    mClock.set(aheadTime);
    ASSERT_TRUE(mSupervisor.evaluateBolus(10.0f, aheadTime).allowed);
    ASSERT_EQ(mLedger.beginDelivery(DeliveryKind::BOLUS, 10.0f, 100.0f, aheadTime), 0);
    ASSERT_EQ(mLedger.commitDelivery(10.0f, 90.0f, false, aheadTime), 0);
    mSupervisor.setReservoirState(true, true, 90.0f);

    // Phone corrects clock backwards by 1 hour -> rejected until acknowledged
    mClock.jumpWallClock(-3600);
    EXPECT_EQ(mSupervisor.evaluateBolus(1.0f, mClock.now()).reason, SafetyRejectReason::CLOCK_JUMP);
    EXPECT_TRUE(mSupervisor.isClockJumpLatched());

    // Explicit acknowledgment lowers min valid timestamp and clears latch
    ASSERT_TRUE(mSupervisor.acknowledgeClockJump(mClock.now()));
    EXPECT_FALSE(mSupervisor.isClockJumpLatched());

    // 5 U is allowed (10 U future record + 5 U <= 20 U hourly cap)
    EXPECT_TRUE(mSupervisor.evaluateBolus(5.0f, mClock.now()).allowed);
    // 11 U is rejected because the future-dated 10 U bolus is conservatively counted in the hourly cap
    EXPECT_EQ(mSupervisor.evaluateBolus(11.0f, mClock.now()).reason, SafetyRejectReason::EXCEEDS_MAX_HOURLY_DELIVERY);
}
