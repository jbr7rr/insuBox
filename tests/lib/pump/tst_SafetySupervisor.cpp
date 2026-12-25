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

TEST_F(SafetySupervisorTest, AllowsValidBolusAndBasalMicroBolus)
{
    const SafetyDecision bolus = mSupervisor.evaluateBolus(2.5f, mClock.now());
    EXPECT_TRUE(bolus.allowed);
    EXPECT_EQ(bolus.reason, SafetyRejectReason::NONE);

    const SafetyDecision basal = mSupervisor.evaluateBasalMicroBolus(0.05f, mClock.now());
    EXPECT_TRUE(basal.allowed);
    EXPECT_EQ(basal.reason, SafetyRejectReason::NONE);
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

TEST_F(SafetySupervisorTest, EnforcesMaxSingleBolusMaxHourlyAndMaxIob)
{
    SafetyLimits limits{};
    limits.maxSingleBolusUnits = 5.0f;
    limits.maxHourlyDeliveryUnits = 8.0f;
    limits.maxIobUnits = 10.0f;
    limits.insulinActionMinutes = 180U;
    ASSERT_TRUE(mSupervisor.setLimits(limits));

    // Rejects > max single bolus
    const SafetyDecision tooBig = mSupervisor.evaluateBolus(5.5f, mClock.now());
    EXPECT_FALSE(tooBig.allowed);
    EXPECT_EQ(tooBig.reason, SafetyRejectReason::EXCEEDS_MAX_SINGLE_BOLUS);
    EXPECT_EQ(tooBig.annunciation, AnnunciationType::MAX_DELIVERY);

    // Record 5.0 U delivered now -> another 3.5 U exceeds 8.0 U hourly cap
    ASSERT_EQ(mLedger.beginDelivery(DeliveryKind::BOLUS, 5.0f, 100.0f, mClock.now()), 0);
    ASSERT_EQ(mLedger.commitDelivery(5.0f, 95.0f, false, mClock.now()), 0);
    mSupervisor.setReservoirState(true, true, 95.0f);

    const SafetyDecision hourlyExceeded = mSupervisor.evaluateBolus(3.5f, mClock.now());
    EXPECT_FALSE(hourlyExceeded.allowed);
    EXPECT_EQ(hourlyExceeded.reason, SafetyRejectReason::EXCEEDS_MAX_HOURLY_DELIVERY);
    EXPECT_EQ(hourlyExceeded.annunciation, AnnunciationType::MAX_DELIVERY);

    // Advance 61 minutes in small steps so clock jump does not trigger:
    // hourly window clears, while IOB retains ~66% of 5.0 U (~3.3 U) plus another 5.0 U.
    for (int i = 0; i < 13; ++i)
    {
        mClock.advance(300);
        ASSERT_TRUE(mSupervisor.evaluateBolus(0.1f, mClock.now()).allowed);
    }
    ASSERT_EQ(mLedger.beginDelivery(DeliveryKind::BOLUS, 5.0f, 95.0f, mClock.now()), 0);
    ASSERT_EQ(mLedger.commitDelivery(5.0f, 90.0f, false, mClock.now()), 0);

    // Now hourly = 5.0 U (cap 8.0 -> allows up to 3.0 U), IOB = ~3.19 + 5.0 = ~8.19 U (cap 10.0 -> rejects 2.5 U!)
    const SafetyDecision iobExceeded = mSupervisor.evaluateBolus(2.5f, mClock.now());
    EXPECT_FALSE(iobExceeded.allowed);
    EXPECT_EQ(iobExceeded.reason, SafetyRejectReason::EXCEEDS_MAX_IOB);
    EXPECT_EQ(iobExceeded.annunciation, AnnunciationType::MAX_DELIVERY);
}

TEST_F(SafetySupervisorTest, EnforcesReservoirAttachedPrimedAndVolumeChecks)
{
    // Insufficient reservoir
    mSupervisor.setReservoirState(true, true, 1.0f);
    const SafetyDecision lowRes = mSupervisor.evaluateBolus(2.0f, mClock.now());
    EXPECT_EQ(lowRes.reason, SafetyRejectReason::INSUFFICIENT_RESERVOIR);
    EXPECT_EQ(lowRes.annunciation, AnnunciationType::RESERVOIR_EMPTY);

    // Unknown reservoir level
    mSupervisor.setReservoirState(true, false, 0.0f);
    EXPECT_EQ(mSupervisor.evaluateBolus(0.5f, mClock.now()).reason, SafetyRejectReason::INSUFFICIENT_RESERVOIR);

    // Not primed
    mSupervisor.setReservoirState(true, true, 100.0f);
    mSupervisor.setPrimed(false);
    const SafetyDecision notPrimed = mSupervisor.evaluateBolus(1.0f, mClock.now());
    EXPECT_EQ(notPrimed.reason, SafetyRejectReason::NOT_PRIMED);
    EXPECT_EQ(notPrimed.annunciation, AnnunciationType::PRIMING_ISSUE);

    // Reservoir detached clears primed and blocks both bolus and prime
    mSupervisor.setPrimed(true);
    mSupervisor.setReservoirState(false, false, 0.0f);
    EXPECT_FALSE(mSupervisor.isPrimed());
    EXPECT_EQ(mSupervisor.evaluateBolus(1.0f, mClock.now()).reason, SafetyRejectReason::RESERVOIR_DETACHED);
    EXPECT_EQ(mSupervisor.evaluatePrime().reason, SafetyRejectReason::RESERVOIR_DETACHED);

    // Cannot mark primed while detached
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

    // Fault lockout blocks everything except stop and cannot be cleared via setActiveMode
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

    // Stop and retract remain allowed when USB is connected
    EXPECT_TRUE(mSupervisor.evaluateStop().allowed);
    EXPECT_TRUE(mSupervisor.evaluateRetract().allowed);

    mSupervisor.setUsbConnected(false);
    EXPECT_TRUE(mSupervisor.evaluateBolus(1.0f, mClock.now()).allowed);
}

TEST_F(SafetySupervisorTest, DetectsForwardAndBackwardClockJumpsAndRequiresAck)
{
    ASSERT_TRUE(mSupervisor.evaluateBolus(1.0f, mClock.now()).allowed);

    // Forward jump > 600s latches clock jump
    mClock.advance(3600);
    const SafetyDecision jump = mSupervisor.evaluateBolus(1.0f, mClock.now());
    EXPECT_FALSE(jump.allowed);
    EXPECT_EQ(jump.reason, SafetyRejectReason::CLOCK_JUMP);
    EXPECT_EQ(jump.annunciation, AnnunciationType::DATE_TIME_ISSUE);
    EXPECT_TRUE(mSupervisor.isClockJumpLatched());

    // Subsequent calls remain blocked until acknowledged
    EXPECT_EQ(mSupervisor.evaluateBolus(1.0f, mClock.now()).reason, SafetyRejectReason::CLOCK_JUMP);
    EXPECT_FALSE(mSupervisor.acknowledgeClockJump(0));
    ASSERT_TRUE(mSupervisor.acknowledgeClockJump(mClock.now()));
    EXPECT_FALSE(mSupervisor.isClockJumpLatched());
    EXPECT_TRUE(mSupervisor.evaluateBolus(1.0f, mClock.now()).allowed);

    // Backward jump also latches
    mClock.set(mClock.now() - 10);
    EXPECT_EQ(mSupervisor.evaluateBolus(1.0f, mClock.now()).reason, SafetyRejectReason::CLOCK_JUMP);
    EXPECT_TRUE(mSupervisor.isClockJumpLatched());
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
    invalidStruct.segments[0] = BasalSegment{60U, 1.0f}; // Must start at minute 0
    EXPECT_EQ(mSupervisor.evaluateBasalProfile(invalidStruct).reason, SafetyRejectReason::INVALID_INPUT);

    SafetyLimits badLimits{};
    badLimits.maxIobUnits = -5.0f;
    EXPECT_FALSE(mSupervisor.setLimits(badLimits));
}

TEST_F(SafetySupervisorTest, CoversRemainingBranchesForBasalMicroBolusTbrAndProfile)
{
    SafetyLimits limits{};
    limits.maxSingleBolusUnits = 2.0f;
    limits.maxBasalRateUph = 3.0f;
    ASSERT_TRUE(mSupervisor.setLimits(limits));

    // Basal micro-bolus exceeding max single bolus
    EXPECT_EQ(mSupervisor.evaluateBasalMicroBolus(2.5f, mClock.now()).reason,
              SafetyRejectReason::EXCEEDS_MAX_SINGLE_BOLUS);

    // TBR with NaN rate
    EXPECT_EQ(mSupervisor.evaluateTempBasal(std::numeric_limits<float>::quiet_NaN(), 30U, mClock.now()).reason,
              SafetyRejectReason::INVALID_INPUT);

    // TBR with invalid clock timestamp (<= 0)
    EXPECT_EQ(mSupervisor.evaluateTempBasal(1.0f, 30U, 0).reason, SafetyRejectReason::INVALID_INPUT);

    // TBR when not primed and when reservoir detached
    mSupervisor.setPrimed(false);
    EXPECT_EQ(mSupervisor.evaluateTempBasal(1.0f, 30U, mClock.now()).reason, SafetyRejectReason::NOT_PRIMED);

    mSupervisor.setReservoirState(false, false, -1.0f);
    EXPECT_EQ(mSupervisor.evaluateTempBasal(1.0f, 30U, mClock.now()).reason, SafetyRejectReason::RESERVOIR_DETACHED);

    // Reservoir state with NaN / negative level marks level unknown
    mSupervisor.setReservoirState(true, true, -5.0f);
    EXPECT_FALSE(mSupervisor.isReservoirLevelKnown());
    mSupervisor.setReservoirState(true, true, std::numeric_limits<float>::quiet_NaN());
    EXPECT_FALSE(mSupervisor.isReservoirLevelKnown());

    // setFaultLockout(false) when already IDLE is safe no-op; setActiveMode(FAULT_LOCKOUT) while faulted is safe
    mSupervisor.setFaultLockout(false);
    mSupervisor.setFaultLockout(true);
    mSupervisor.setActiveMode(PumpActiveMode::FAULT_LOCKOUT);
    mSupervisor.setFaultLockout(false);

    // Empty and oversized basal profiles
    BasalProfile emptyProfile{};
    emptyProfile.segmentCount = 0U;
    EXPECT_EQ(mSupervisor.evaluateBasalProfile(emptyProfile).reason, SafetyRejectReason::INVALID_INPUT);

    BasalProfile oversizedProfile{};
    oversizedProfile.segmentCount = BasalProfile::MAX_SEGMENTS + 1U;
    EXPECT_EQ(mSupervisor.evaluateBasalProfile(oversizedProfile).reason, SafetyRejectReason::INVALID_INPUT);
}
