#include "mocks/FakeClock.h"
#include "mocks/InMemoryStorage.h"
#include <gtest/gtest.h>
#include <pump/DeliveryLedger.h>
#include <pump/SafetySupervisor.h>
#include <utility>
#include <vector>

#include <limits>

namespace
{
    class SafetySupervisorTest : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            ASSERT_EQ(mLedger.init(), 0);
            mSupervisor.setCalibrated(true);
            mSupervisor.setTimeZoneKnown(true);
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
    // Arrange
    const time_t initialTime = mClock.now();

    // Act
    const SafetyDecision bolusDecision = mSupervisor.evaluateBolus(2.5f, initialTime);
    const SafetyDecision basalDecision = mSupervisor.evaluateBasalMicroBolus(0.05f, initialTime);

    // Assert
    EXPECT_TRUE(bolusDecision.allowed);
    EXPECT_TRUE(basalDecision.allowed);

    // Act
    // Waiting 2 hours between boluses advances both wall clock and uptime -> NOT a clock jump
    mClock.advance(7200);
    const SafetyDecision postIdleBolus = mSupervisor.evaluateBolus(1.0f, mClock.now());

    // Assert
    EXPECT_TRUE(postIdleBolus.allowed);
    EXPECT_FALSE(mSupervisor.isClockJumpLatched());
}

TEST_F(SafetySupervisorTest, RejectsInvalidNumericAndTimestampInputs)
{
    // Arrange
    const time_t now = mClock.now();

    // Act & Assert
    EXPECT_EQ(mSupervisor.evaluateBolus(0.0f, now).reason, SafetyRejectReason::INVALID_INPUT);
    EXPECT_EQ(mSupervisor.evaluateBolus(-1.0f, now).reason, SafetyRejectReason::INVALID_INPUT);
    EXPECT_EQ(mSupervisor.evaluateBolus(std::numeric_limits<float>::quiet_NaN(), now).reason,
              SafetyRejectReason::INVALID_INPUT);
    EXPECT_EQ(mSupervisor.evaluateBolus(std::numeric_limits<float>::infinity(), now).reason,
              SafetyRejectReason::INVALID_INPUT);
    EXPECT_EQ(mSupervisor.evaluateBolus(1.0f, -1).reason, SafetyRejectReason::INVALID_INPUT);

    // Arrange
    mClock.set(0);

    // Act
    const SafetyDecision badClock = mSupervisor.evaluateBolus(1.0f, 100);

    // Assert
    EXPECT_FALSE(badClock.allowed);
    EXPECT_EQ(badClock.reason, SafetyRejectReason::INVALID_INPUT);
    EXPECT_EQ(badClock.annunciation, AnnunciationType::DATE_TIME_ISSUE);
}

TEST_F(SafetySupervisorTest, EnforcesMaxSingleBolusAndMaxHourlyDelivery)
{
    // Arrange
    SafetyLimits limits{};
    limits.maxSingleBolusUnits = 5.0f;
    limits.maxHourlyDeliveryUnits = 8.0f;
    ASSERT_TRUE(mSupervisor.setLimits(limits));

    // Act
    const SafetyDecision tooBig = mSupervisor.evaluateBolus(5.5f, mClock.now());

    // Assert
    EXPECT_FALSE(tooBig.allowed);
    EXPECT_EQ(tooBig.reason, SafetyRejectReason::EXCEEDS_MAX_SINGLE_BOLUS);
    EXPECT_EQ(tooBig.annunciation, AnnunciationType::MAX_DELIVERY);

    // Arrange
    ASSERT_EQ(mLedger.beginDelivery(DeliveryKind::BOLUS, 5.0f, 100.0f, mClock.now()), 0);
    ASSERT_EQ(mLedger.commitDelivery(5.0f, 95.0f, false, mClock.now()), 0);
    mSupervisor.setReservoirState(true, true, 95.0f);

    // Act
    const SafetyDecision hourlyExceeded = mSupervisor.evaluateBolus(3.5f, mClock.now());

    // Assert
    EXPECT_FALSE(hourlyExceeded.allowed);
    EXPECT_EQ(hourlyExceeded.reason, SafetyRejectReason::EXCEEDS_MAX_HOURLY_DELIVERY);
    EXPECT_EQ(hourlyExceeded.annunciation, AnnunciationType::MAX_DELIVERY);

    // Act
    // Advance 65 minutes normally: hourly window clears so a 5.0 U bolus is allowed again
    mClock.advance(3900);
    const SafetyDecision allowedAfterWindow = mSupervisor.evaluateBolus(5.0f, mClock.now());

    // Assert
    EXPECT_TRUE(allowedAfterWindow.allowed);
}

TEST_F(SafetySupervisorTest, EnforcesReservoirAttachedPrimedAndVolumeChecks)
{
    // Arrange
    mSupervisor.setReservoirState(true, true, 1.0f);

    // Act
    const SafetyDecision lowRes = mSupervisor.evaluateBolus(2.0f, mClock.now());

    // Assert
    EXPECT_EQ(lowRes.reason, SafetyRejectReason::INSUFFICIENT_RESERVOIR);
    EXPECT_EQ(lowRes.annunciation, AnnunciationType::RESERVOIR_LOW);

    // Arrange
    mSupervisor.setReservoirState(true, true, 0.0f);

    // Act
    const SafetyDecision emptyRes = mSupervisor.evaluateBolus(0.5f, mClock.now());

    // Assert
    EXPECT_EQ(emptyRes.reason, SafetyRejectReason::INSUFFICIENT_RESERVOIR);
    EXPECT_EQ(emptyRes.annunciation, AnnunciationType::RESERVOIR_EMPTY);

    // Arrange
    mSupervisor.setReservoirState(true, false, 0.0f);

    // Act & Assert
    EXPECT_EQ(mSupervisor.evaluateBolus(0.5f, mClock.now()).reason, SafetyRejectReason::INSUFFICIENT_RESERVOIR);

    // Arrange
    mSupervisor.setReservoirState(true, true, 100.0f);
    mSupervisor.setPrimed(false);

    // Act
    const SafetyDecision notPrimed = mSupervisor.evaluateBolus(1.0f, mClock.now());

    // Assert
    EXPECT_EQ(notPrimed.reason, SafetyRejectReason::NOT_PRIMED);
    EXPECT_EQ(notPrimed.annunciation, AnnunciationType::PRIMING_ISSUE);

    // Arrange
    mSupervisor.setPrimed(true);

    // Act
    mSupervisor.setReservoirState(false, false, 0.0f);

    // Assert
    EXPECT_FALSE(mSupervisor.isPrimed());
    EXPECT_EQ(mSupervisor.evaluateBolus(1.0f, mClock.now()).reason, SafetyRejectReason::RESERVOIR_DETACHED);
    EXPECT_EQ(mSupervisor.evaluatePrime().reason, SafetyRejectReason::RESERVOIR_DETACHED);

    // Act
    mSupervisor.setPrimed(true);

    // Assert
    EXPECT_FALSE(mSupervisor.isPrimed());
}

TEST_F(SafetySupervisorTest, EnforcesActiveModeMutexAndFaultLockoutAndStopAlwaysAllowed)
{
    // Arrange
    mSupervisor.setActiveMode(PumpActiveMode::DELIVERING_BOLUS);

    // Act & Assert
    EXPECT_EQ(mSupervisor.evaluateBolus(1.0f, mClock.now()).reason, SafetyRejectReason::PUMP_BUSY);
    EXPECT_EQ(mSupervisor.evaluatePrime().reason, SafetyRejectReason::PUMP_BUSY);
    EXPECT_EQ(mSupervisor.evaluateRetract().reason, SafetyRejectReason::PUMP_BUSY);
    EXPECT_TRUE(mSupervisor.evaluateStop().allowed);

    // Act
    mSupervisor.setActiveMode(PumpActiveMode::IDLE);

    // Assert
    EXPECT_TRUE(mSupervisor.evaluatePrime().allowed);
    EXPECT_TRUE(mSupervisor.evaluateRetract().allowed);

    // Act
    mSupervisor.latchFault(FaultLockoutFlags::STORAGE);

    // Assert
    EXPECT_TRUE(mSupervisor.isFaulted());
    mSupervisor.setActiveMode(PumpActiveMode::IDLE);
    EXPECT_TRUE(mSupervisor.isFaulted());

    EXPECT_EQ(mSupervisor.evaluateBolus(1.0f, mClock.now()).reason, SafetyRejectReason::FAULT_LOCKOUT);
    EXPECT_EQ(mSupervisor.evaluatePrime().reason, SafetyRejectReason::FAULT_LOCKOUT);
    EXPECT_EQ(mSupervisor.evaluateRetract().reason, SafetyRejectReason::FAULT_LOCKOUT);
    EXPECT_EQ(mSupervisor.evaluateTempBasal(1.0f, 30U, mClock.now()).reason, SafetyRejectReason::FAULT_LOCKOUT);
    EXPECT_TRUE(mSupervisor.evaluateStop().allowed);

    // Act
    mSupervisor.clearFault(FaultLockoutFlags::STORAGE);

    // Assert
    EXPECT_FALSE(mSupervisor.isFaulted());
    EXPECT_TRUE(mSupervisor.evaluateBolus(1.0f, mClock.now()).allowed);
}

TEST_F(SafetySupervisorTest, EnforcesUsbWearInterlock)
{
    // Arrange & Act
    mSupervisor.setUsbConnected(true);

    // Assert
    EXPECT_TRUE(mSupervisor.isUsbConnected());

    // Act
    const SafetyDecision bolus = mSupervisor.evaluateBolus(1.0f, mClock.now());

    // Assert
    EXPECT_FALSE(bolus.allowed);
    EXPECT_EQ(bolus.reason, SafetyRejectReason::USB_WEAR_INTERLOCK);
    EXPECT_EQ(bolus.annunciation, AnnunciationType::SYSTEM_ISSUE);

    EXPECT_EQ(mSupervisor.evaluateBasalMicroBolus(0.05f, mClock.now()).reason, SafetyRejectReason::USB_WEAR_INTERLOCK);
    EXPECT_EQ(mSupervisor.evaluateTempBasal(1.0f, 30U, mClock.now()).reason, SafetyRejectReason::USB_WEAR_INTERLOCK);
    EXPECT_EQ(mSupervisor.evaluatePrime().reason, SafetyRejectReason::USB_WEAR_INTERLOCK);

    EXPECT_TRUE(mSupervisor.evaluateStop().allowed);
    EXPECT_TRUE(mSupervisor.evaluateRetract().allowed);

    // Act
    mSupervisor.setUsbConnected(false);

    // Assert
    EXPECT_TRUE(mSupervisor.evaluateBolus(1.0f, mClock.now()).allowed);
}

TEST_F(SafetySupervisorTest, isClockReady_Should_MatchDeliveryGate_When_ClockIsNotSet)
{
    // Arrange: delivery is refused without latching a clock jump
    SafetySupervisor supervisor(mClock, mLedger);
    supervisor.setTimeZoneKnown(true);
    supervisor.seedMinValidTimestamp(1700000500);
    EXPECT_EQ(supervisor.evaluateBolus(1.0f, 120).reason, SafetyRejectReason::CLOCK_JUMP);

    // Assert
    EXPECT_FALSE(supervisor.isClockJumpLatched());
    EXPECT_FALSE(supervisor.isClockReady(0));
    EXPECT_FALSE(supervisor.isClockReady(120));
    EXPECT_FALSE(supervisor.isClockReady(1700000400));
    EXPECT_TRUE(supervisor.isClockReady(1700000600));
}

TEST_F(SafetySupervisorTest, isDeliveryReady_Should_MatchDeliveryGate_When_AnythingBlocksDelivery)
{
    // Arrange
    const time_t now = mClock.now();
    ASSERT_TRUE(mSupervisor.isDeliveryReady(now));
    const std::vector<std::pair<void (*)(SafetySupervisor &), void (*)(SafetySupervisor &)>> blockers = {
        {[](SafetySupervisor &s) { s.setUsbConnected(true); }, [](SafetySupervisor &s) { s.setUsbConnected(false); }},
        {[](SafetySupervisor &s) { s.setCalibrated(false); }, [](SafetySupervisor &s) { s.setCalibrated(true); }},
        {[](SafetySupervisor &s) { s.setPrimed(false); }, [](SafetySupervisor &s) { s.setPrimed(true); }},
        {[](SafetySupervisor &s) { s.setReservoirState(false, false, 0.0f); },
         [](SafetySupervisor &s) {
             s.setReservoirState(true, true, 100.0f);
             s.setPrimed(true);
         }},
        {[](SafetySupervisor &s) { s.setReservoirState(true, false, 0.0f); },
         [](SafetySupervisor &s) {
             s.setReservoirState(true, true, 100.0f);
             s.setPrimed(true);
         }},
    };

    for (const auto &[block, recover] : blockers)
    {
        // Act and assert
        block(mSupervisor);
        EXPECT_FALSE(mSupervisor.isDeliveryReady(now));
        EXPECT_FALSE(mSupervisor.evaluateBasalMicroBolus(0.05f, now).allowed);
        recover(mSupervisor);
        EXPECT_TRUE(mSupervisor.isDeliveryReady(now));
        EXPECT_TRUE(mSupervisor.evaluateBasalMicroBolus(0.05f, now).allowed);
    }
}

TEST_F(SafetySupervisorTest, DetectsWallClockJumpsAndPostRebootUnsyncedClock)
{
    // Arrange
    // Seeded minimum timestamp blocks post-reboot 1970 epoch clock until synced
    mSupervisor.seedMinValidTimestamp(1700000500);
    mSupervisor.seedMinValidTimestamp(1700000100); // Lower seed is ignored

    // Act & Assert
    EXPECT_EQ(mSupervisor.evaluateBolus(1.0f, mClock.now()).reason, SafetyRejectReason::CLOCK_JUMP);

    // Arrange
    mClock.set(1700000600);
    ASSERT_TRUE(mSupervisor.evaluateBolus(1.0f, mClock.now()).allowed);

    // Act
    // Wall clock jumps +3600s without uptime advancing -> CLOCK_JUMP latched
    mClock.jumpWallClock(3600);
    const SafetyDecision jump = mSupervisor.evaluateBolus(1.0f, mClock.now());

    // Assert
    EXPECT_FALSE(jump.allowed);
    EXPECT_EQ(jump.reason, SafetyRejectReason::CLOCK_JUMP);
    EXPECT_EQ(jump.annunciation, AnnunciationType::DATE_TIME_ISSUE);
    EXPECT_TRUE(mSupervisor.isClockJumpLatched());

    EXPECT_EQ(mSupervisor.evaluateBolus(1.0f, mClock.now()).reason, SafetyRejectReason::CLOCK_JUMP);
    EXPECT_FALSE(mSupervisor.acknowledgeClockJump(0));

    // Act
    ASSERT_TRUE(mSupervisor.acknowledgeClockJump(mClock.now()));

    // Assert
    EXPECT_FALSE(mSupervisor.isClockJumpLatched());
    EXPECT_TRUE(mSupervisor.evaluateBolus(1.0f, mClock.now()).allowed);

    // Act
    // Small backward CTS/NTP drift (<= 60s) is tolerated without latching
    mClock.jumpWallClock(-10);

    // Assert
    EXPECT_TRUE(mSupervisor.evaluateBolus(1.0f, mClock.now()).allowed);
    EXPECT_FALSE(mSupervisor.isClockJumpLatched());

    // Act
    // Larger backward jump (> 60s) latches CLOCK_JUMP
    mClock.jumpWallClock(-120);

    // Assert
    EXPECT_EQ(mSupervisor.evaluateBolus(1.0f, mClock.now()).reason, SafetyRejectReason::CLOCK_JUMP);
    EXPECT_TRUE(mSupervisor.isClockJumpLatched());

    // Act
    ASSERT_TRUE(mSupervisor.acknowledgeClockJump(mClock.now()));

    // Assert
    EXPECT_FALSE(mSupervisor.isClockJumpLatched());
    EXPECT_TRUE(mSupervisor.evaluateBolus(1.0f, mClock.now()).allowed);
}

TEST_F(SafetySupervisorTest, ValidatesTempBasalAndBasalProfilesAndLimits)
{
    // Arrange
    SafetyLimits limits{};
    limits.maxBasalRateUph = 3.0f;
    ASSERT_TRUE(mSupervisor.setLimits(limits));

    BasalProfile valid{};
    valid.segmentCount = 2U;
    valid.segments[0] = BasalSegment{0U, 1.0f};
    valid.segments[1] = BasalSegment{600U, 2.5f};

    BasalProfile exceedsMax = valid;
    exceedsMax.segments[1].rateUph = 4.0f;

    BasalProfile invalidStruct{};
    invalidStruct.segmentCount = 1U;
    invalidStruct.segments[0] = BasalSegment{60U, 1.0f};

    SafetyLimits badLimits{};
    badLimits.maxHourlyDeliveryUnits = -5.0f;

    // Act & Assert
    EXPECT_TRUE(mSupervisor.evaluateTempBasal(2.5f, 60U, mClock.now()).allowed);
    EXPECT_EQ(mSupervisor.evaluateTempBasal(3.5f, 60U, mClock.now()).reason,
              SafetyRejectReason::EXCEEDS_MAX_BASAL_RATE);
    EXPECT_EQ(mSupervisor.evaluateTempBasal(-0.1f, 60U, mClock.now()).reason, SafetyRejectReason::INVALID_INPUT);
    EXPECT_EQ(mSupervisor.evaluateTempBasal(1.0f, 0U, mClock.now()).reason, SafetyRejectReason::INVALID_INPUT);
    EXPECT_EQ(mSupervisor.evaluateTempBasal(1.0f, 1500U, mClock.now()).reason, SafetyRejectReason::INVALID_INPUT);

    EXPECT_TRUE(mSupervisor.evaluateBasalProfile(valid).allowed);
    EXPECT_EQ(mSupervisor.evaluateBasalProfile(exceedsMax).reason, SafetyRejectReason::EXCEEDS_MAX_BASAL_RATE);
    EXPECT_EQ(mSupervisor.evaluateBasalProfile(invalidStruct).reason, SafetyRejectReason::INVALID_INPUT);
    EXPECT_FALSE(mSupervisor.setLimits(badLimits));
}

TEST_F(SafetySupervisorTest, CoversRemainingBranchesForBasalMicroBolusTbrAndProfile)
{
    // Arrange
    SafetyLimits limits{};
    limits.maxSingleBolusUnits = 2.0f;
    limits.maxBasalRateUph = 3.0f;
    ASSERT_TRUE(mSupervisor.setLimits(limits));

    // Act & Assert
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

    mSupervisor.clearFault(FaultLockoutFlags::STORAGE);
    mSupervisor.latchFault(FaultLockoutFlags::STORAGE);
    mSupervisor.setActiveMode(PumpActiveMode::FAULT_LOCKOUT);
    mSupervisor.clearFault(FaultLockoutFlags::STORAGE);

    BasalProfile emptyProfile{};
    emptyProfile.segmentCount = 0U;
    EXPECT_EQ(mSupervisor.evaluateBasalProfile(emptyProfile).reason, SafetyRejectReason::INVALID_INPUT);

    BasalProfile oversizedProfile{};
    oversizedProfile.segmentCount = BasalProfile::MAX_SEGMENTS + 1U;
    EXPECT_EQ(mSupervisor.evaluateBasalProfile(oversizedProfile).reason, SafetyRejectReason::INVALID_INPUT);

    // Arrange
    // Explicitly cover small backward drift allowed and larger backward jump latched on fresh supervisor
    InMemoryStorage freshStorage;
    DeliveryLedger freshLedger(freshStorage);
    ASSERT_EQ(freshLedger.init(), 0);
    FakeClock backClock{1700000000, 100};
    SafetySupervisor freshSup(backClock, freshLedger);
    freshSup.setCalibrated(true);
    freshSup.setTimeZoneKnown(true);
    freshSup.setReservoirState(true, true, 50.0f);
    freshSup.setPrimed(true);
    ASSERT_TRUE(freshSup.evaluateBolus(1.0f, backClock.now()).allowed);

    // Act
    backClock.jumpWallClock(-5);

    // Assert
    EXPECT_TRUE(freshSup.evaluateBolus(1.0f, backClock.now()).allowed);

    // Act
    backClock.jumpWallClock(-120);

    // Assert
    EXPECT_EQ(freshSup.evaluateBolus(1.0f, backClock.now()).reason, SafetyRejectReason::CLOCK_JUMP);
}

TEST_F(SafetySupervisorTest, BackwardClockCorrectionAcknowledgeAllowsDeliveryAndCountsFutureRecords)
{
    // Arrange
    // Deliver 10 U while clock is 1 hour ahead
    const time_t aheadTime = mClock.now() + 3600;
    mClock.set(aheadTime);
    ASSERT_TRUE(mSupervisor.evaluateBolus(10.0f, aheadTime).allowed);
    ASSERT_EQ(mLedger.beginDelivery(DeliveryKind::BOLUS, 10.0f, 100.0f, aheadTime), 0);
    ASSERT_EQ(mLedger.commitDelivery(10.0f, 90.0f, false, aheadTime), 0);
    mSupervisor.setReservoirState(true, true, 90.0f);

    // Act
    // Phone corrects clock backwards by 1 hour -> rejected until acknowledged
    mClock.jumpWallClock(-3600);

    // Assert
    EXPECT_EQ(mSupervisor.evaluateBolus(1.0f, mClock.now()).reason, SafetyRejectReason::CLOCK_JUMP);
    EXPECT_TRUE(mSupervisor.isClockJumpLatched());

    // Act
    // Explicit acknowledgment lowers min valid timestamp and clears latch
    ASSERT_TRUE(mSupervisor.acknowledgeClockJump(mClock.now()));

    // Assert
    EXPECT_FALSE(mSupervisor.isClockJumpLatched());
    // 5 U is allowed (10 U future record + 5 U <= 20 U hourly cap)
    EXPECT_TRUE(mSupervisor.evaluateBolus(5.0f, mClock.now()).allowed);
    // 11 U is rejected because the future-dated 10 U bolus is conservatively counted in the hourly cap
    EXPECT_EQ(mSupervisor.evaluateBolus(11.0f, mClock.now()).reason, SafetyRejectReason::EXCEEDS_MAX_HOURLY_DELIVERY);
}

TEST_F(SafetySupervisorTest, MultiFaultLockoutMaskBlocksDeliveryAndAllowsRetractPrimeOnlyForEmpty)
{
    // Arrange — latch RESERVOIR_EMPTY only
    mSupervisor.latchFault(FaultLockoutFlags::RESERVOIR_EMPTY);

    // Assert — therapy is blocked, but Retract and Prime are allowed for cartridge change
    const SafetyDecision bolusBlocked = mSupervisor.evaluateBolus(1.0f, mClock.now());
    EXPECT_FALSE(bolusBlocked.allowed);
    EXPECT_EQ(bolusBlocked.reason, SafetyRejectReason::FAULT_LOCKOUT);
    EXPECT_EQ(bolusBlocked.annunciation, AnnunciationType::RESERVOIR_EMPTY);
    EXPECT_FALSE(mSupervisor.evaluateTempBasal(1.0f, 30U, mClock.now()).allowed);
    EXPECT_TRUE(mSupervisor.evaluateRetract().allowed);
    EXPECT_TRUE(mSupervisor.evaluatePrime().allowed);

    // Act — also latch OCCLUSION: now Retract and Prime are blocked too
    mSupervisor.latchFault(FaultLockoutFlags::OCCLUSION);
    EXPECT_FALSE(mSupervisor.evaluateRetract().allowed);
    EXPECT_EQ(mSupervisor.evaluateRetract().annunciation, AnnunciationType::OCCLUSION_DETECTED);
    EXPECT_FALSE(mSupervisor.evaluatePrime().allowed);

    // Act — clear OCCLUSION, latch HARDWARE
    mSupervisor.clearFault(FaultLockoutFlags::OCCLUSION);
    mSupervisor.latchFault(FaultLockoutFlags::HARDWARE);
    EXPECT_EQ(mSupervisor.evaluateBolus(1.0f, mClock.now()).annunciation, AnnunciationType::MECHANICAL_ISSUE);
    EXPECT_FALSE(mSupervisor.evaluateRetract().allowed);

    // Act — clear HARDWARE and RESERVOIR_EMPTY -> back to IDLE
    mSupervisor.clearFault(FaultLockoutFlags::HARDWARE | FaultLockoutFlags::RESERVOIR_EMPTY);
    EXPECT_FALSE(mSupervisor.isFaulted());
    EXPECT_EQ(mSupervisor.getActiveMode(), PumpActiveMode::IDLE);
    EXPECT_TRUE(mSupervisor.evaluateBolus(1.0f, mClock.now()).allowed);
}

TEST_F(SafetySupervisorTest, LowReservoirAndEmptyBoundsRespectConfigurableThreshold)
{
    // Arrange — default 20 U low-reservoir warning
    mSupervisor.setReservoirState(true, true, 25.0f);
    EXPECT_FALSE(mSupervisor.isReservoirLow());
    EXPECT_FALSE(mSupervisor.isReservoirEmpty());

    mSupervisor.setReservoirState(true, true, 20.0f);
    EXPECT_TRUE(mSupervisor.isReservoirLow());
    EXPECT_FALSE(mSupervisor.isReservoirEmpty());

    mSupervisor.setReservoirState(true, true, 0.0f);
    EXPECT_FALSE(mSupervisor.isReservoirLow());
    EXPECT_TRUE(mSupervisor.isReservoirEmpty());

    // Act — customize lowReservoirWarningUnits to 30 U and reject out-of-range values
    SafetyLimits custom = mSupervisor.getLimits();
    custom.lowReservoirWarningUnits = -1.0f;
    EXPECT_FALSE(mSupervisor.setLimits(custom));
    custom.lowReservoirWarningUnits = SafetyLimits::HARD_MAX_LOW_RESERVOIR_WARNING_U + 1.0f;
    EXPECT_FALSE(mSupervisor.setLimits(custom));

    custom.lowReservoirWarningUnits = 30.0f;
    ASSERT_TRUE(mSupervisor.setLimits(custom));
    mSupervisor.setReservoirState(true, true, 25.0f);
    EXPECT_TRUE(mSupervisor.isReservoirLow());
}

TEST_F(SafetySupervisorTest, PatientTypeCeilingsAndRiskComparisonAreEnforced)
{
    // Arrange & Assert — Child tier ceilings (5 U bolus, 2 U/h basal, 7 U/h hourly)
    SafetyLimits child = SafetyLimits::defaultsFor(PatientType::CHILD);
    EXPECT_EQ(child.patientType, PatientType::CHILD);
    EXPECT_TRUE(child.isValid());
    ASSERT_TRUE(mSupervisor.setLimits(child));

    SafetyLimits childTooHigh = child;
    childTooHigh.maxSingleBolusUnits = 5.1f;
    EXPECT_FALSE(childTooHigh.isValid());
    EXPECT_FALSE(mSupervisor.setLimits(childTooHigh));

    childTooHigh = child;
    childTooHigh.maxBasalRateUph = 2.1f;
    EXPECT_FALSE(childTooHigh.isValid());
    EXPECT_FALSE(mSupervisor.setLimits(childTooHigh));

    childTooHigh = child;
    childTooHigh.maxHourlyDeliveryUnits = 7.1f;
    EXPECT_FALSE(childTooHigh.isValid());
    EXPECT_FALSE(mSupervisor.setLimits(childTooHigh));

    // Arrange & Assert — Adult tier ceilings (17 U bolus, 10 U/h basal, 27 U/h hourly)
    SafetyLimits adult = SafetyLimits::defaultsFor(PatientType::ADULT);
    EXPECT_TRUE(adult.isValid());
    EXPECT_TRUE(adult.raisesRiskComparedTo(child));
    EXPECT_FALSE(child.raisesRiskComparedTo(adult));
    ASSERT_TRUE(mSupervisor.setLimits(adult));

    SafetyLimits adultTooHigh = adult;
    adultTooHigh.maxSingleBolusUnits = 17.5f;
    EXPECT_FALSE(adultTooHigh.isValid());
    EXPECT_FALSE(mSupervisor.setLimits(adultTooHigh));

    // Arrange & Assert — Insulin-Resistant tier ceilings (60 U bolus, 25 U/h basal, 85 U/h hourly)
    SafetyLimits ir = SafetyLimits::defaultsFor(PatientType::INSULIN_RESISTANT);
    EXPECT_TRUE(ir.isValid());
    EXPECT_TRUE(ir.raisesRiskComparedTo(adult));
    ASSERT_TRUE(mSupervisor.setLimits(ir));

    ir.maxSingleBolusUnits = 60.0f;
    ir.maxBasalRateUph = 25.0f;
    ir.maxHourlyDeliveryUnits = 85.0f;
    EXPECT_TRUE(ir.isValid());
    ASSERT_TRUE(mSupervisor.setLimits(ir));

    SafetyLimits irTooHigh = ir;
    irTooHigh.maxSingleBolusUnits = 60.5f;
    EXPECT_FALSE(irTooHigh.isValid());
    EXPECT_FALSE(mSupervisor.setLimits(irTooHigh));

    // Reject invalid PatientType enum value
    SafetyLimits invalidType = adult;
    invalidType.patientType = static_cast<PatientType>(99U);
    EXPECT_FALSE(invalidType.isValid());
    EXPECT_FALSE(mSupervisor.setLimits(invalidType));
}

TEST_F(SafetySupervisorTest, UncalibratedUnitBlocksTherapyAndPrimeButAllowsRetractAndStop)
{
    // Arrange — fresh supervisor defaults fail-closed to uncalibrated
    InMemoryStorage freshStorage;
    DeliveryLedger freshLedger(freshStorage);
    ASSERT_EQ(freshLedger.init(), 0);
    SafetySupervisor uncalibratedSup(mClock, freshLedger);
    uncalibratedSup.setTimeZoneKnown(true);
    uncalibratedSup.setReservoirState(true, true, 150.0f);
    uncalibratedSup.setPrimed(true);

    // Act & Assert
    EXPECT_FALSE(uncalibratedSup.isCalibrated());
    const SafetyDecision bolusDec = uncalibratedSup.evaluateBolus(1.0f, mClock.now());
    EXPECT_FALSE(bolusDec.allowed);
    EXPECT_EQ(bolusDec.reason, SafetyRejectReason::NOT_CALIBRATED);
    EXPECT_EQ(bolusDec.annunciation, AnnunciationType::SYSTEM_ISSUE);

    const SafetyDecision basalDec = uncalibratedSup.evaluateBasalMicroBolus(0.05f, mClock.now());
    EXPECT_FALSE(basalDec.allowed);
    EXPECT_EQ(basalDec.reason, SafetyRejectReason::NOT_CALIBRATED);

    const SafetyDecision tbrDec = uncalibratedSup.evaluateTempBasal(1.0f, 30U, mClock.now());
    EXPECT_FALSE(tbrDec.allowed);
    EXPECT_EQ(tbrDec.reason, SafetyRejectReason::NOT_CALIBRATED);

    const SafetyDecision primeDec = uncalibratedSup.evaluatePrime();
    EXPECT_FALSE(primeDec.allowed);
    EXPECT_EQ(primeDec.reason, SafetyRejectReason::NOT_CALIBRATED);

    // Retract (which triggers calibration sweep) and Stop remain permitted
    EXPECT_TRUE(uncalibratedSup.evaluateRetract().allowed);
    EXPECT_TRUE(uncalibratedSup.evaluateStop().allowed);

    // Act — mark calibrated
    uncalibratedSup.setCalibrated(true);
    EXPECT_TRUE(uncalibratedSup.isCalibrated());
    EXPECT_TRUE(uncalibratedSup.evaluateBolus(1.0f, mClock.now()).allowed);
    EXPECT_TRUE(uncalibratedSup.evaluatePrime().allowed);
}

TEST_F(SafetySupervisorTest, delivery_Should_BeRefused_When_NoTimeZoneIsSet)
{
    // Arrange
    mSupervisor.setTimeZoneKnown(false);
    const time_t now = mClock.now();

    // Act
    const SafetyDecision bolus = mSupervisor.evaluateBolus(1.0f, now);
    const SafetyDecision basal = mSupervisor.evaluateBasalMicroBolus(0.05f, now);
    const SafetyDecision tempBasal = mSupervisor.evaluateTempBasal(1.0f, 30U, now);

    // Assert
    for (const SafetyDecision &decision : {bolus, basal, tempBasal})
    {
        EXPECT_FALSE(decision.allowed);
        EXPECT_EQ(decision.reason, SafetyRejectReason::TIME_ZONE_NOT_SET);
        EXPECT_EQ(decision.annunciation, AnnunciationType::DATE_TIME_ISSUE);
    }
    EXPECT_FALSE(mSupervisor.isDeliveryReady(now));
    EXPECT_FALSE(mSupervisor.isClockReady(now));
    EXPECT_TRUE(mSupervisor.isTimeValid(now));

    // Act
    mSupervisor.setTimeZoneKnown(true);

    // Assert
    EXPECT_TRUE(mSupervisor.evaluateBolus(1.0f, now).allowed);
    EXPECT_TRUE(mSupervisor.isDeliveryReady(now));
}

TEST_F(SafetySupervisorTest, MagneticInterferenceBlocksDeliveryAndClearsWhenResolved)
{
    // Arrange
    const time_t now = mClock.now();
    ASSERT_TRUE(mSupervisor.isDeliveryReady(now));

    // Act
    mSupervisor.setMagneticInterference(true);

    // Assert
    EXPECT_TRUE(mSupervisor.isMagneticInterference());
    EXPECT_FALSE(mSupervisor.isDeliveryReady(now));

    const SafetyDecision bolus = mSupervisor.evaluateBolus(1.0f, now);
    EXPECT_FALSE(bolus.allowed);
    EXPECT_EQ(bolus.reason, SafetyRejectReason::MAGNETIC_INTERFERENCE);
    EXPECT_EQ(bolus.annunciation, AnnunciationType::MAGNETIC_INTERFERENCE);

    const SafetyDecision basal = mSupervisor.evaluateBasalMicroBolus(0.05f, now);
    EXPECT_FALSE(basal.allowed);
    EXPECT_EQ(basal.reason, SafetyRejectReason::MAGNETIC_INTERFERENCE);

    const SafetyDecision tbr = mSupervisor.evaluateTempBasal(1.0f, 30U, now);
    EXPECT_FALSE(tbr.allowed);
    EXPECT_EQ(tbr.reason, SafetyRejectReason::MAGNETIC_INTERFERENCE);

    EXPECT_FALSE(mSupervisor.evaluatePrime().allowed);
    EXPECT_FALSE(mSupervisor.evaluateRetract().allowed);

    // Act
    mSupervisor.setMagneticInterference(false);

    // Assert
    EXPECT_FALSE(mSupervisor.isMagneticInterference());
    EXPECT_TRUE(mSupervisor.isDeliveryReady(now));
    EXPECT_TRUE(mSupervisor.evaluateBolus(1.0f, now).allowed);
}

TEST_F(SafetySupervisorTest, MagneticFaultLockoutBlocksDeliveryAndMapsToMagneticFaultAnnunciation)
{
    // Arrange
    const time_t now = mClock.now();

    // Act
    mSupervisor.latchFault(FaultLockoutFlags::MAGNETIC);

    // Assert
    EXPECT_TRUE(mSupervisor.isFaulted());
    EXPECT_TRUE(mSupervisor.hasFault(FaultLockoutFlags::MAGNETIC));
    const SafetyDecision bolus = mSupervisor.evaluateBolus(1.0f, now);
    EXPECT_FALSE(bolus.allowed);
    EXPECT_EQ(bolus.reason, SafetyRejectReason::FAULT_LOCKOUT);
    EXPECT_EQ(bolus.annunciation, AnnunciationType::MAGNETIC_FAULT);
    EXPECT_FALSE(mSupervisor.evaluatePrime().allowed);
    EXPECT_FALSE(mSupervisor.evaluateRetract().allowed);

    // Act
    mSupervisor.clearFault(FaultLockoutFlags::MAGNETIC);

    // Assert
    EXPECT_FALSE(mSupervisor.isFaulted());
    EXPECT_TRUE(mSupervisor.evaluateBolus(1.0f, now).allowed);
}

TEST_F(SafetySupervisorTest, CalibrateNeedsRetractedPlungerAndFollowsRetractLockoutRules)
{
    // Arrange — an uncalibrated, unprimed unit without reservoir must still be able to calibrate
    mSupervisor.setCalibrated(false);
    mSupervisor.setPrimed(false);
    mSupervisor.setReservoirState(false, false, 0.0f);

    // Act & Assert — not retracted
    const SafetyDecision notRetracted = mSupervisor.evaluateCalibrate();
    EXPECT_FALSE(notRetracted.allowed);
    EXPECT_EQ(notRetracted.reason, SafetyRejectReason::NOT_RETRACTED);

    // Retracted and idle -> allowed, also with only the empty-reservoir lockout
    mSupervisor.setRetracted(true);
    EXPECT_TRUE(mSupervisor.isRetracted());
    EXPECT_TRUE(mSupervisor.evaluateCalibrate().allowed);
    mSupervisor.latchFault(FaultLockoutFlags::RESERVOIR_EMPTY);
    EXPECT_TRUE(mSupervisor.evaluateCalibrate().allowed);

    // Any other lockout blocks it
    mSupervisor.latchFault(FaultLockoutFlags::HARDWARE);
    const SafetyDecision locked = mSupervisor.evaluateCalibrate();
    EXPECT_FALSE(locked.allowed);
    EXPECT_EQ(locked.reason, SafetyRejectReason::FAULT_LOCKOUT);
    mSupervisor.clearFault(FaultLockoutFlags::HARDWARE);
    mSupervisor.clearFault(FaultLockoutFlags::RESERVOIR_EMPTY);

    // Live stray field blocks it (it would corrupt the LUT)
    mSupervisor.setMagneticInterference(true);
    EXPECT_EQ(mSupervisor.evaluateCalibrate().reason, SafetyRejectReason::MAGNETIC_INTERFERENCE);
    mSupervisor.setMagneticInterference(false);

    // Busy blocks it
    mSupervisor.setActiveMode(PumpActiveMode::RETRACTING);
    EXPECT_EQ(mSupervisor.evaluateCalibrate().reason, SafetyRejectReason::PUMP_BUSY);
}
