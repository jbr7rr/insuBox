#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <pump/insubox/motor/Motor.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/crc.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include "mocks/FakeMotorHardware.h"
#include "mocks/MockMotorCallback.h"

using namespace ::testing;

namespace
{
#ifdef CONFIG_IB_PUMP_INSUBOX_MOTOR_M3_1_298
    constexpr int STEPS_PER_UNIT = 1090;
    constexpr int32_t EXPECTED_ONE_UNIT_STEPS = 1092;
    constexpr uint32_t INTERVAL_MIN_NS = 750000U;
    constexpr uint32_t INTERVAL_MAX_NS = 15000000U;
    constexpr uint32_t RAMP_START_INTERVAL_NS = 4U * INTERVAL_MIN_NS;
    constexpr bool INVERT_DIRECTION = false;
#elif defined(CONFIG_IB_PUMP_INSUBOX_MOTOR_M3_1_50)
    constexpr int STEPS_PER_UNIT = 187;
    constexpr int32_t EXPECTED_ONE_UNIT_STEPS = 188;
    constexpr uint32_t INTERVAL_MIN_NS = 750000U;
    constexpr uint32_t INTERVAL_MAX_NS = 90000000U;
    constexpr uint32_t RAMP_START_INTERVAL_NS = 50000000U;
    constexpr bool INVERT_DIRECTION = true;
#else
#error "No motor configuration selected"
#endif
    constexpr int INDEXER_CYCLE_STEPS = 4 * static_cast<int>(microstepDivisor(MicrostepMode::Full));
    constexpr uint32_t RAMP_MAX_STEPS = 160U * microstepDivisor(MicrostepMode::Full);

    K_THREAD_STACK_DEFINE(sCustomWorkqStack, 4096);

    int32_t expectedAlignedSteps(float units)
    {
        const double rawCycles = (static_cast<double>(units) * STEPS_PER_UNIT) / INDEXER_CYCLE_STEPS;
        return static_cast<int32_t>(std::llround(rawCycles)) * INDEXER_CYCLE_STEPS;
    }

    size_t findEventIndex(const std::vector<std::string> &events, const std::string &target, size_t startIndex = 0)
    {
        for (size_t i = startIndex; i < events.size(); ++i)
        {
            if (events[i] == target)
            {
                return i;
            }
        }
        return events.size();
    }

    class MotorTest : public ::testing::Test
    {
    protected:
        FakeMotorEventLog mEventLog;
        FakeStepperDriver mDriver{mEventLog};
        FakeStepTimer mTimer{mEventLog};
        MockMotorCallback mCallback;
        struct k_sem mDoneSem = {};

        void SetUp() override
        {
            k_sem_init(&mDoneSem, 0, 10);
            settings_subsys_init();
            settings_delete("ib/plPos");
            mEventLog.clear();
            mDriver.reset();
            mTimer.reset();
        }

        void TearDown() override
        {
            k_sleep(K_MSEC(5));
        }

        void tickStep(Motor &motor)
        {
            ASSERT_TRUE(mTimer.state.running);
            motor.onStepTimerTick();
        }

        void runUntilTimerStops(Motor &motor, uint32_t maxTicks = 500000U)
        {
            for (uint32_t i = 0; i < maxTicks && mTimer.state.running; ++i)
            {
                motor.onStepTimerTick();
            }
            ASSERT_FALSE(mTimer.state.running);
        }

        void triggerFault(Motor &motor)
        {
            ASSERT_TRUE(mDriver.state.faultIrqEnabled);
            motor.onDriverFault();
        }

        void waitForTimerStart(int timeoutMs = 200)
        {
            ASSERT_EQ(mTimer.waitForStart(timeoutMs), 0);
        }

        void waitForCompletion(int timeoutMs = 200)
        {
            ASSERT_EQ(k_sem_take(&mDoneSem, K_MSEC(timeoutMs)), 0);
        }

        void expectDriverShutdown() const
        {
            EXPECT_FALSE(mDriver.state.enabled);
            EXPECT_TRUE(mDriver.state.sleeping);
            EXPECT_FALSE(mDriver.state.faultIrqEnabled);
            EXPECT_EQ(mDriver.state.lastPwmPulseNs, 0U);
        }

        void expectSafeShutdownOrder(const std::vector<std::string> &events, size_t startIndex = 0)
        {
            const size_t disableIrqIdx = findEventIndex(events, "disableFaultIrq", startIndex);
            const size_t disableEnIdx = findEventIndex(events, "setEnable(false)", disableIrqIdx);
            const size_t sleepIdx = findEventIndex(events, "setSleep(true)", disableEnIdx);
            const size_t vrefZeroIdx = findEventIndex(events, "setVrefPwm(10000,0)", sleepIdx);

            EXPECT_LT(disableIrqIdx, events.size());
            EXPECT_LT(disableEnIdx, events.size());
            EXPECT_LT(sleepIdx, events.size());
            EXPECT_LT(vrefZeroIdx, events.size());
            EXPECT_LT(disableIrqIdx, disableEnIdx);
            EXPECT_LT(disableEnIdx, sleepIdx);
            EXPECT_LT(sleepIdx, vrefZeroIdx);
        }
    };

    TEST_F(MotorTest, Constructor_Should_ConfigureFullMicrostepLeaveDriverIdleAndRestorePosition)
    {
        // Act
        Motor motor{mCallback, mDriver, mTimer};

        // Assert
        EXPECT_EQ(mDriver.state.setMicrostepCount, 1U);
        EXPECT_EQ(mDriver.state.lastMicrostep, MicrostepMode::Full);
        expectDriverShutdown();
        EXPECT_FALSE(mTimer.state.running);
        EXPECT_FALSE(motor.getPosition().has_value());
    }

    TEST_F(MotorTest, SetPosition_Should_AlignToIndexerCycleAndPersistAcrossReinstantiation)
    {
        // Arrange
        const int32_t expectedSteps = expectedAlignedSteps(42.5f);
        const float expectedPos = static_cast<float>(expectedSteps) / STEPS_PER_UNIT;
        ASSERT_EQ(expectedSteps % INDEXER_CYCLE_STEPS, 0);

        // Act
        {
            Motor motor{mCallback, mDriver, mTimer};
            EXPECT_EQ(motor.setPosition(42.5f), 0);
            ASSERT_TRUE(motor.getPosition().has_value());
            EXPECT_FLOAT_EQ(motor.getPosition().value(), expectedPos);
        }

        mEventLog.clear();
        mDriver.reset();
        mTimer.reset();

        Motor reloaded{mCallback, mDriver, mTimer};

        // Assert
        ASSERT_TRUE(reloaded.getPosition().has_value());
        EXPECT_FLOAT_EQ(reloaded.getPosition().value(), expectedPos);
    }

    TEST_F(MotorTest, SetPosition_Should_RejectNonFiniteAndClearPositionShouldDeletePersistedSetting)
    {
        // Arrange
        {
            Motor motor{mCallback, mDriver, mTimer};

            // Act & Assert
            EXPECT_EQ(motor.setPosition(std::numeric_limits<float>::quiet_NaN()), -EINVAL);
            EXPECT_EQ(motor.setPosition(std::numeric_limits<float>::infinity()), -EINVAL);
            EXPECT_EQ(motor.setPosition(-std::numeric_limits<float>::infinity()), -EINVAL);
            EXPECT_FALSE(motor.getPosition().has_value());

            // Arrange
            ASSERT_EQ(motor.setPosition(25.0f), 0);
            ASSERT_TRUE(motor.getPosition().has_value());

            // Act
            motor.clearPosition();

            // Assert
            EXPECT_FALSE(motor.getPosition().has_value());
            EXPECT_EQ(motor.deliver(1.0f, 50, 100), -ENOENT);
        }

        // Arrange
        mEventLog.clear();
        mDriver.reset();
        mTimer.reset();

        // Act
        Motor reloaded{mCallback, mDriver, mTimer};

        // Assert
        EXPECT_FALSE(reloaded.getPosition().has_value());
    }

    TEST_F(MotorTest, DeliverAndMoveToPosition_Should_ValidateParametersRejectUnsetAndRejectWhenBusy)
    {
        // Arrange
        Motor motor{mCallback, mDriver, mTimer};

        // Act & Assert
        EXPECT_EQ(motor.deliver(1.0f, 50, 100), -ENOENT);
        EXPECT_EQ(motor.moveToPosition(1.0f, 50, 100), -ENOENT);
        EXPECT_EQ(mDriver.state.enableCount, 0U);
        EXPECT_EQ(mTimer.state.startCount, 0U);

        // Arrange
        ASSERT_EQ(motor.setPosition(0.0f), 0);

        // Act & Assert
        EXPECT_EQ(motor.deliver(-1.0f, 50, 100), -EINVAL);
        EXPECT_EQ(motor.deliver(0.0f, 50, 100), -EINVAL);
        EXPECT_EQ(motor.deliver(0.001f, 50, 100), -EINVAL); // quantizes to 0 steps
        EXPECT_EQ(motor.deliver(std::numeric_limits<float>::quiet_NaN(), 50, 100), -EINVAL);
        EXPECT_EQ(motor.deliver(std::numeric_limits<float>::infinity(), 50, 100), -EINVAL);
        EXPECT_EQ(motor.deliver(1.0f, 0, 100), -EINVAL);
        EXPECT_EQ(motor.deliver(1.0f, 101, 100), -EINVAL);
        EXPECT_EQ(motor.deliver(1.0f, 50, 0), -EINVAL);
        EXPECT_EQ(motor.deliver(1.0f, 50, 151), -EINVAL);
        EXPECT_EQ(motor.moveToPosition(std::numeric_limits<float>::quiet_NaN(), 70, 100), -EINVAL);
        EXPECT_EQ(motor.moveToPosition(std::numeric_limits<float>::infinity(), 70, 100), -EINVAL);
        EXPECT_EQ(mDriver.state.enableCount, 0U);
        EXPECT_EQ(mTimer.state.startCount, 0U);

        // Arrange
        ASSERT_EQ(motor.deliver(1.0f, 50, 100), 0);

        // Act & Assert
        EXPECT_EQ(motor.deliver(1.0f, 50, 100), -EBUSY);
        EXPECT_EQ(motor.moveToPosition(2.0f, 50, 100), -EBUSY);
        waitForTimerStart();
        EXPECT_EQ(motor.deliver(1.0f, 50, 100), -EBUSY);

        EXPECT_CALL(mCallback, onMotorCompleted(_, _, true, false)).WillOnce([this]() { k_sem_give(&mDoneSem); });
        motor.stop();
        waitForCompletion();
    }

    TEST_F(MotorTest, MoveToPosition_Should_AlignTargetsToIndexerCycleWithoutCumulativeDrift)
    {
        // Arrange
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(0.0f), 0);

        EXPECT_CALL(mCallback, onMotorCompleted(_, _, false, false)).WillRepeatedly([this]() {
            k_sem_give(&mDoneSem);
        });

        const float targets[] = {1.0f, 2.0f, 3.0f, -0.25f, 5.0f};

        for (size_t i = 0; i < 5; ++i)
        {
            // Act
            ASSERT_EQ(motor.moveToPosition(targets[i], 70, 100), 0);
            waitForTimerStart();
            runUntilTimerStops(motor);
            waitForCompletion();

            // Assert
            const int32_t expectedStepPos = expectedAlignedSteps(targets[i]);
            EXPECT_EQ(mDriver.state.signedStepCount, INVERT_DIRECTION ? -expectedStepPos : expectedStepPos);
            EXPECT_EQ(mDriver.state.signedStepCount % INDEXER_CYCLE_STEPS, 0);
        }
    }

    TEST_F(MotorTest, EnableSequence_Should_ConfigureDriverWaitSettleCheckFaultEnableIrqThenStartTimer)
    {
        // Arrange
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(0.0f), 0);
        mEventLog.clear();

        // Act
        const int64_t callStartMs = k_uptime_get();
        ASSERT_EQ(motor.deliver(0.25f, 50, 100), 0);

        // Assert
        EXPECT_LT(k_uptime_get() - callStartMs, 20);
        EXPECT_FALSE(mTimer.state.running);

        waitForTimerStart();
        EXPECT_GE(mTimer.state.lastStartTimestampMs - mDriver.state.lastEnableTimestampMs, 25);

        const auto events = mEventLog.snapshot();
        const std::vector<std::string> expectedSequence = {
            "setVrefPwm(10000,4100)", INVERT_DIRECTION ? "setDirection(false)" : "setDirection(true)",
            "setSleep(false)",        "setEnable(true)",
            "isFaultActive",          "enableFaultIrq",
            "isFaultActive",          "timer.start",
        };
        EXPECT_EQ(events, expectedSequence);

        EXPECT_CALL(mCallback, onMotorCompleted(_, _, true, false)).WillOnce([this]() { k_sem_give(&mDoneSem); });
        motor.stop();
        waitForCompletion();
    }

    TEST_F(MotorTest, EnableSequence_Should_AbortAndShutdownIfPreExistingFaultDetected)
    {
        // Arrange
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(0.0f), 0);
        mEventLog.clear();
        mDriver.state.faultActive = true;

        EXPECT_CALL(mCallback, onMotorCompleted(0.0f, FloatNear(0.0f, 0.001f), false, true)).WillOnce([this]() {
            k_sem_give(&mDoneSem);
        });

        // Act
        EXPECT_EQ(motor.deliver(1.0f, 50, 100), 0);
        waitForCompletion();

        // Assert
        EXPECT_EQ(mTimer.state.startCount, 0U);
        expectDriverShutdown();

        const auto events = mEventLog.snapshot();
        EXPECT_EQ(findEventIndex(events, "enableFaultIrq"), events.size());
        const size_t faultCheckIdx = findEventIndex(events, "isFaultActive");
        ASSERT_LT(faultCheckIdx, events.size());
        expectSafeShutdownOrder(events, faultCheckIdx);
    }

    TEST_F(MotorTest, EnableSequence_Should_CatchFaultAssertedInEdgeRaceWindowAfterArmingIrq)
    {
        // Arrange
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(5.0f), 0);
        const float preMovePos = motor.getPosition().value();
        mEventLog.clear();
        mDriver.state.faultActiveOnCall = 2U;

        EXPECT_CALL(mCallback, onMotorCompleted(0.0f, FloatNear(preMovePos, 0.001f), false, true)).WillOnce([this]() {
            k_sem_give(&mDoneSem);
        });

        // Act
        ASSERT_EQ(motor.deliver(1.0f, 50, 100), 0);
        waitForCompletion();

        // Assert
        EXPECT_EQ(mTimer.state.startCount, 0U);
        expectDriverShutdown();

        const auto events = mEventLog.snapshot();
        const size_t armIdx = findEventIndex(events, "enableFaultIrq");
        ASSERT_LT(armIdx, events.size());
        const size_t postArmCheckIdx = findEventIndex(events, "isFaultActive", armIdx + 1U);
        ASSERT_LT(postArmCheckIdx, events.size());
        expectSafeShutdownOrder(events, postArmCheckIdx);
    }

    TEST_F(MotorTest, StopDuringStarting_Should_CancelSettleDisableDriverAndNotifyStopped)
    {
        // Arrange
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(10.0f), 0);
        const float preMovePos = motor.getPosition().value();
        mEventLog.clear();

        EXPECT_CALL(mCallback, onMotorCompleted(0.0f, FloatNear(preMovePos, 0.001f), true, false)).WillOnce([this]() {
            k_sem_give(&mDoneSem);
        });

        // Act
        ASSERT_EQ(motor.deliver(1.0f, 50, 100), 0);
        motor.stop();
        waitForCompletion();

        // Assert
        EXPECT_EQ(mTimer.state.startCount, 0U);
        EXPECT_EQ(mDriver.state.stepPulseCount, 0U);
        expectDriverShutdown();

        const auto events = mEventLog.snapshot();
        const size_t enableIdx = findEventIndex(events, "setEnable(true)");
        ASSERT_LT(enableIdx, events.size());
        expectSafeShutdownOrder(events, enableIdx);
    }

    TEST_F(MotorTest, FaultIrqDuringStarting_Should_AbortWithoutStartingTimer)
    {
        // Arrange
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(10.0f), 0);
        const float preMovePos = motor.getPosition().value();
        mEventLog.clear();

        mDriver.state.onEnableFaultIrq = [&motor]() { motor.onDriverFault(); };

        EXPECT_CALL(mCallback, onMotorCompleted(0.0f, FloatNear(preMovePos, 0.001f), false, true)).WillOnce([this]() {
            k_sem_give(&mDoneSem);
        });

        // Act
        ASSERT_EQ(motor.deliver(1.0f, 50, 100), 0);
        waitForCompletion();

        // Assert
        EXPECT_EQ(mTimer.state.startCount, 0U);
        EXPECT_EQ(mDriver.state.stepPulseCount, 0U);
        expectDriverShutdown();
    }

    TEST_F(MotorTest, Deliver_LowSpeed_Should_StepConstantIntervalAndShutdownSafely)
    {
        // Arrange
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(0.0f), 0);

        const int32_t expectedSteps = expectedAlignedSteps(1.0f);
        ASSERT_EQ(expectedSteps, EXPECTED_ONE_UNIT_STEPS);
        const float expectedPos = static_cast<float>(expectedSteps) / STEPS_PER_UNIT;

        EXPECT_CALL(mCallback,
                    onMotorCompleted(FloatNear(expectedPos, 0.001f), FloatNear(expectedPos, 0.001f), false, false))
            .WillOnce([this]() { k_sem_give(&mDoneSem); });

        // Act
        // Speed 40 stays below RAMP_START_INTERVAL_NS on both 1:298 and 1:50 configs.
        ASSERT_EQ(motor.deliver(1.0f, 40, 100), 0);
        waitForTimerStart();
        runUntilTimerStops(motor);
        waitForCompletion();

        // Assert
        EXPECT_EQ(mDriver.state.stepPulseCount, static_cast<uint32_t>(expectedSteps));
        EXPECT_EQ(mDriver.state.signedStepCount, INVERT_DIRECTION ? -expectedSteps : expectedSteps);

        const uint32_t expectedInterval =
            INTERVAL_MIN_NS +
            static_cast<uint32_t>((static_cast<uint64_t>(INTERVAL_MAX_NS - INTERVAL_MIN_NS) * 60U) / 100U);
        const auto &intervals = mTimer.state.intervalHistoryNs;
        ASSERT_EQ(intervals.size(), static_cast<size_t>(expectedSteps));
        for (uint32_t interval : intervals)
        {
            EXPECT_EQ(interval, expectedInterval);
        }

        const auto &pwmPulses = mDriver.state.pwmPulseHistoryNs;
        ASSERT_EQ(pwmPulses.size(), 2U);
        EXPECT_EQ(pwmPulses[0], 4100U); // 100% power -> 41% of 10000 ns
        EXPECT_EQ(pwmPulses[1], 0U);

        const auto events = mEventLog.snapshot();
        const size_t timerStopIdx = findEventIndex(events, "timer.stop");
        ASSERT_LT(timerStopIdx, events.size());
        expectSafeShutdownOrder(events, timerStopIdx);
        expectDriverShutdown();

        // Verify persisted in NVS
        const float expectedReloadedPos = static_cast<float>(expectedAlignedSteps(expectedPos)) / STEPS_PER_UNIT;
        Motor reloaded{mCallback, mDriver, mTimer};
        ASSERT_TRUE(reloaded.getPosition().has_value());
        EXPECT_NEAR(reloaded.getPosition().value(), expectedReloadedPos, 0.001f);
    }

    TEST_F(MotorTest, MoveToPosition_HighSpeed_Should_RampSmoothlyPerStepToTargetInterval)
    {
        // Arrange
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(10.0f), 0);

        EXPECT_CALL(mCallback, onMotorCompleted(FloatNear(-1.0f, 0.01f), FloatNear(9.0f, 0.01f), false, false))
            .WillOnce([this]() { k_sem_give(&mDoneSem); });

        // Act
        ASSERT_EQ(motor.moveToPosition(9.0f, 100, 110), 0);
        waitForTimerStart();
        EXPECT_EQ(mDriver.state.directionForward, INVERT_DIRECTION);
        ASSERT_EQ(mDriver.state.pwmPulseHistoryNs.size(), 1U);
        EXPECT_EQ(mDriver.state.pwmPulseHistoryNs[0], 4510U); // 110% power -> 45.1% of 10000 ns

        runUntilTimerStops(motor);
        waitForCompletion();

        // Assert
        const int32_t expectedDelta = expectedAlignedSteps(10.0f) - expectedAlignedSteps(9.0f);
        const auto &intervals = mTimer.state.intervalHistoryNs;
        ASSERT_EQ(intervals.size(), static_cast<size_t>(expectedDelta));
        ASSERT_GT(intervals.size(), static_cast<size_t>(RAMP_MAX_STEPS));

        EXPECT_EQ(intervals.front(), RAMP_START_INTERVAL_NS);
        for (size_t i = 1; i <= RAMP_MAX_STEPS; ++i)
        {
            EXPECT_LT(intervals[i], intervals[i - 1]) << "Ramp must strictly decrease at step " << i;
        }
        EXPECT_EQ(intervals[RAMP_MAX_STEPS], INTERVAL_MIN_NS);
        for (size_t i = RAMP_MAX_STEPS; i < intervals.size(); ++i)
        {
            EXPECT_EQ(intervals[i], INTERVAL_MIN_NS) << "Post-ramp interval must stay flat at step " << i;
        }
    }

    TEST_F(MotorTest, Deliver_IntermediateHighSpeed_Should_ScaleRampStepsProportionally)
    {
        // Arrange
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(0.0f), 0);

        EXPECT_CALL(mCallback, onMotorCompleted(_, _, false, false)).WillOnce([this]() { k_sem_give(&mDoneSem); });

        // Act
        ASSERT_EQ(motor.deliver(1.0f, 97, 100), 0);
        waitForTimerStart();
        runUntilTimerStops(motor);
        waitForCompletion();

        // Assert
        const uint32_t targetInterval = INTERVAL_MIN_NS + ((INTERVAL_MAX_NS - INTERVAL_MIN_NS) * 3U) / 100U;
        const auto &intervals = mTimer.state.intervalHistoryNs;
        ASSERT_GT(intervals.size(), static_cast<size_t>(RAMP_MAX_STEPS));
        EXPECT_EQ(intervals.front(), RAMP_START_INTERVAL_NS);
        EXPECT_EQ(intervals.back(), targetInterval);

        size_t reachedTargetIdx = 0;
        for (size_t i = 0; i < intervals.size(); ++i)
        {
            if (intervals[i] == targetInterval)
            {
                reachedTargetIdx = i;
                break;
            }
        }
        EXPECT_GT(reachedTargetIdx, 0U);
        EXPECT_LT(reachedTargetIdx, static_cast<size_t>(RAMP_MAX_STEPS));
        for (size_t i = 1; i <= reachedTargetIdx; ++i)
        {
            EXPECT_LT(intervals[i], intervals[i - 1]);
        }
        for (size_t i = reachedTargetIdx; i < intervals.size(); ++i)
        {
            EXPECT_EQ(intervals[i], targetInterval);
        }
    }

    TEST_F(MotorTest, Deliver_ShortHighSpeedMove_Should_TerminateCleanlyMidRamp)
    {
        // Arrange
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(0.0f), 0);

        const int32_t expectedSteps = expectedAlignedSteps(0.05f); // 56 steps < 160 ramp steps
        ASSERT_LT(static_cast<uint32_t>(expectedSteps), RAMP_MAX_STEPS);
        const float expectedPos = static_cast<float>(expectedSteps) / STEPS_PER_UNIT;

        EXPECT_CALL(mCallback,
                    onMotorCompleted(FloatNear(expectedPos, 0.001f), FloatNear(expectedPos, 0.001f), false, false))
            .WillOnce([this]() { k_sem_give(&mDoneSem); });

        // Act
        ASSERT_EQ(motor.deliver(0.05f, 100, 100), 0);
        waitForTimerStart();
        runUntilTimerStops(motor);
        waitForCompletion();

        // Assert
        const auto &intervals = mTimer.state.intervalHistoryNs;
        ASSERT_EQ(intervals.size(), static_cast<size_t>(expectedSteps));
        EXPECT_EQ(intervals.front(), RAMP_START_INTERVAL_NS);
        EXPECT_GT(intervals.back(), INTERVAL_MIN_NS);
        for (size_t i = 1; i < intervals.size(); ++i)
        {
            EXPECT_LT(intervals[i], intervals[i - 1]);
        }
    }

    TEST_F(MotorTest, Stop_Should_HaltTimerImmediatelyShutdownSafelyAndPersistPartialPosition)
    {
        // Arrange
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(100.0f), 0);
        const int32_t initialSteps = expectedAlignedSteps(100.0f);

        ASSERT_EQ(motor.moveToPosition(10.0f, 100, 110), 0);
        waitForTimerStart();
        constexpr int32_t STEPS_TAKEN = 100;
        for (int32_t i = 0; i < STEPS_TAKEN; ++i)
        {
            tickStep(motor);
        }

        const float expectedNewPos = static_cast<float>(initialSteps - STEPS_TAKEN) / STEPS_PER_UNIT;
        const float expectedDelivered = expectedNewPos - (static_cast<float>(initialSteps) / STEPS_PER_UNIT);

        EXPECT_CALL(mCallback, onMotorCompleted(FloatNear(expectedDelivered, 0.001f), FloatNear(expectedNewPos, 0.001f),
                                                true, false))
            .WillOnce([this]() { k_sem_give(&mDoneSem); });

        // Act
        motor.stop();
        EXPECT_FALSE(mTimer.state.running);
        waitForCompletion();

        // Assert
        const auto events = mEventLog.snapshot();
        const size_t timerStopIdx = findEventIndex(events, "timer.stop");
        ASSERT_LT(timerStopIdx, events.size());
        expectSafeShutdownOrder(events, timerStopIdx);

        Motor reloaded{mCallback, mDriver, mTimer};
        ASSERT_TRUE(reloaded.getPosition().has_value());
        EXPECT_NEAR(reloaded.getPosition().value(), expectedNewPos, 0.001f);
    }

    TEST_F(MotorTest, DriverFault_Should_HaltImmediatelyKeepActualStepsPersistPartialAndIgnoreLateTicks)
    {
        // Arrange
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(100.0f), 0);
        const int32_t initialSteps = expectedAlignedSteps(100.0f);
        const float preMovePos = motor.getPosition().value();

        ASSERT_EQ(motor.moveToPosition(10.0f, 100, 110), 0);
        waitForTimerStart();
        constexpr int32_t STEPS_BEFORE_FAULT = 50;
        for (int32_t i = 0; i < STEPS_BEFORE_FAULT; ++i)
        {
            tickStep(motor);
        }
        const uint32_t pulsesBeforeFault = mDriver.state.stepPulseCount;
        const float expectedPos = static_cast<float>(initialSteps - STEPS_BEFORE_FAULT) / STEPS_PER_UNIT;
        const float expectedDelivered = expectedPos - preMovePos;

        EXPECT_CALL(mCallback,
                    onMotorCompleted(FloatNear(expectedDelivered, 0.001f), FloatNear(expectedPos, 0.001f), false, true))
            .WillOnce([this]() { k_sem_give(&mDoneSem); });

        // Act
        triggerFault(motor);

        // Assert
        EXPECT_FALSE(mTimer.state.running);
        EXPECT_FALSE(mDriver.state.faultIrqEnabled);

        // Act
        // Spurious late step tick arriving after fault must be ignored completely.
        motor.onStepTimerTick();

        // Assert
        EXPECT_EQ(mDriver.state.stepPulseCount, pulsesBeforeFault);

        waitForCompletion();

        ASSERT_TRUE(motor.getPosition().has_value());
        EXPECT_NEAR(motor.getPosition().value(), expectedPos, 0.001f);
        expectDriverShutdown();

        // NVS persists the actual pulsed position; reload re-aligns to the nearest 4-step
        // indexer boundary (<= 2 full steps ~= 0.002 U).
        const float expectedReloadedPos = static_cast<float>(expectedAlignedSteps(expectedPos)) / STEPS_PER_UNIT;
        Motor reloaded{mCallback, mDriver, mTimer};
        ASSERT_TRUE(reloaded.getPosition().has_value());
        EXPECT_NEAR(reloaded.getPosition().value(), expectedReloadedPos, 0.001f);
    }

    TEST_F(MotorTest, MoveToPosition_ZeroDelta_Should_CompleteWithoutEnergizingDriverOrWritingNvs)
    {
        // Arrange
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(10.0f), 0);
        const float currentPos = motor.getPosition().value();
        // Delete persisted NVS key while RAM position stays 10.0 so we can verify no flash write occurs.
        ASSERT_EQ(settings_delete("ib/plPos"), 0);
        mEventLog.clear();

        EXPECT_CALL(mCallback, onMotorCompleted(0.0f, FloatNear(currentPos, 0.001f), false, false)).WillOnce([this]() {
            k_sem_give(&mDoneSem);
        });

        // Act
        ASSERT_EQ(motor.moveToPosition(10.0f, 100, 100), 0);
        waitForCompletion();

        // Assert
        EXPECT_EQ(mDriver.state.enableCount, 0U);
        EXPECT_EQ(mTimer.state.startCount, 0U);
        EXPECT_EQ(mDriver.state.stepPulseCount, 0U);

        Motor reloaded{mCallback, mDriver, mTimer};
        EXPECT_FALSE(reloaded.getPosition().has_value());
    }

    TEST_F(MotorTest, TimerStartFailure_Should_CleanupDriverMaskFaultIrqZeroVrefAndRemainIdle)
    {
        // Arrange
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(0.0f), 0);
        mEventLog.clear();
        mTimer.state.startErr = -EIO;

        EXPECT_CALL(mCallback, onMotorCompleted(0.0f, FloatNear(0.0f, 0.001f), false, true)).WillOnce([this]() {
            k_sem_give(&mDoneSem);
        });

        // Act
        ASSERT_EQ(motor.deliver(1.0f, 50, 100), 0);
        waitForCompletion();

        // Assert
        expectDriverShutdown();

        const auto events = mEventLog.snapshot();
        const size_t startIdx = findEventIndex(events, "timer.start");
        ASSERT_LT(startIdx, events.size());
        expectSafeShutdownOrder(events, startIdx);

        // Arrange
        // Motor returned to Idle, so a subsequent move succeeds once error clears.
        mTimer.state.startErr = 0;

        // Act & Assert
        ASSERT_EQ(motor.deliver(0.05f, 50, 100), 0);
        waitForTimerStart();
        EXPECT_CALL(mCallback, onMotorCompleted(_, _, false, false)).WillOnce([this]() { k_sem_give(&mDoneSem); });
        runUntilTimerStops(motor);
        waitForCompletion();
    }

    TEST_F(MotorTest, TimerScheduleNextFailure_Should_StopCleanupAndReportPartialPosition)
    {
        // Arrange
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(50.0f), 0);
        const int32_t initialSteps = expectedAlignedSteps(50.0f);
        const float preMovePos = motor.getPosition().value();
        constexpr int32_t FAIL_AT_CALL = 5;
        mTimer.state.scheduleNextErr = -EIO;
        mTimer.state.scheduleNextFailAtCall = static_cast<uint32_t>(FAIL_AT_CALL);

        const float expectedPos = static_cast<float>(initialSteps + FAIL_AT_CALL) / STEPS_PER_UNIT;
        const float expectedDelivered = expectedPos - preMovePos;
        EXPECT_CALL(mCallback,
                    onMotorCompleted(FloatNear(expectedDelivered, 0.001f), FloatNear(expectedPos, 0.001f), false, true))
            .WillOnce([this]() { k_sem_give(&mDoneSem); });

        // Act
        ASSERT_EQ(motor.deliver(1.0f, 90, 100), 0);
        waitForTimerStart();
        runUntilTimerStops(motor, 20);
        waitForCompletion();

        // Assert
        expectDriverShutdown();
        ASSERT_TRUE(motor.getPosition().has_value());
        EXPECT_NEAR(motor.getPosition().value(), expectedPos, 0.001f);

        const float expectedReloadedPos = static_cast<float>(expectedAlignedSteps(expectedPos)) / STEPS_PER_UNIT;
        Motor reloaded{mCallback, mDriver, mTimer};
        ASSERT_TRUE(reloaded.getPosition().has_value());
        EXPECT_NEAR(reloaded.getPosition().value(), expectedReloadedPos, 0.001f);
    }

    TEST_F(MotorTest, Destructor_Should_StopTimerDisableDriverAndCancelPendingWorkSafely)
    {
        // Arrange
        EXPECT_CALL(mCallback, onMotorCompleted(_, _, _, _)).Times(0);

        // Act
        {
            Motor motor{mCallback, mDriver, mTimer};
            ASSERT_EQ(motor.setPosition(100.0f), 0);
            ASSERT_EQ(motor.moveToPosition(10.0f, 100, 110), 0);
            waitForTimerStart();
            tickStep(motor);
            tickStep(motor);
        }

        // Assert
        EXPECT_FALSE(mTimer.state.running);
        expectDriverShutdown();

        k_sleep(K_MSEC(50));
    }

    TEST_F(MotorTest, DestructorDuringStarting_Should_CancelSettleAndDisableDriverSafely)
    {
        // Arrange
        EXPECT_CALL(mCallback, onMotorCompleted(_, _, _, _)).Times(0);

        // Act
        {
            Motor motor{mCallback, mDriver, mTimer};
            ASSERT_EQ(motor.setPosition(100.0f), 0);
            ASSERT_EQ(motor.moveToPosition(10.0f, 100, 110), 0);
        }

        // Assert
        EXPECT_EQ(mTimer.state.startCount, 0U);
        expectDriverShutdown();

        k_sleep(K_MSEC(50));
        EXPECT_EQ(mTimer.state.startCount, 0U);
    }

    TEST_F(MotorTest, CustomWorkQueue_Should_RunSettleAndCompletionOnInjectedQueue)
    {
        // Arrange
        struct k_work_q customQueue = {};
        k_work_queue_init(&customQueue);
        const struct k_work_queue_config cfg = {.name = "tst_motor_wq", .no_yield = false, .essential = false};
        k_work_queue_start(&customQueue, sCustomWorkqStack, K_THREAD_STACK_SIZEOF(sCustomWorkqStack), -2, &cfg);

        k_tid_t callbackThread = nullptr;

        // Act
        {
            Motor motor{mCallback, mDriver, mTimer, customQueue};
            ASSERT_EQ(motor.setPosition(0.0f), 0);

            EXPECT_CALL(mCallback, onMotorCompleted(_, _, false, false)).WillOnce([this, &callbackThread]() {
                callbackThread = k_current_get();
                k_sem_give(&mDoneSem);
            });

            ASSERT_EQ(motor.deliver(0.05f, 90, 100), 0);
            waitForTimerStart();
            runUntilTimerStops(motor);
            waitForCompletion();
        }

        // Assert
        EXPECT_EQ(callbackThread, k_work_queue_thread_get(&customQueue));
        (void)k_work_queue_stop(&customQueue, K_MSEC(200));
    }

    TEST_F(MotorTest, NormalCompletion_Should_HoldDriverEnergizedBeforeDisabling)
    {
        // Arrange
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(0.0f), 0);

        EXPECT_CALL(mCallback, onMotorCompleted(_, _, false, false)).WillOnce([this]() { k_sem_give(&mDoneSem); });

        // Act
        ASSERT_EQ(motor.deliver(0.05f, 90, 100), 0);
        waitForTimerStart();
        runUntilTimerStops(motor);
        const int64_t finishTs = k_uptime_get();
        waitForCompletion();

        // Assert
        ASSERT_GE(mDriver.state.lastDisableTimestampMs, finishTs);
        EXPECT_GE(mDriver.state.lastDisableTimestampMs - finishTs, Motor::DRIVER_HOLD_TIME_MS - 5);
        expectDriverShutdown();
    }

    TEST_F(MotorTest, Stop_Should_DisableDriverImmediatelyWithoutHoldDelay)
    {
        // Arrange
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(0.0f), 0);

        EXPECT_CALL(mCallback, onMotorCompleted(_, _, true, false)).WillOnce([this]() { k_sem_give(&mDoneSem); });

        ASSERT_EQ(motor.deliver(1.0f, 90, 100), 0);
        waitForTimerStart();
        tickStep(motor);

        // Act
        const int64_t stopTs = k_uptime_get();
        motor.stop();
        waitForCompletion();

        // Assert
        ASSERT_GE(mDriver.state.lastDisableTimestampMs, stopTs);
        EXPECT_LT(mDriver.state.lastDisableTimestampMs - stopTs, Motor::DRIVER_HOLD_TIME_MS / 2);
        expectDriverShutdown();
    }

    TEST_F(MotorTest, FaultDuringHold_Should_DisableImmediatelyAndReportFault)
    {
        // Arrange
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(0.0f), 0);

        EXPECT_CALL(mCallback, onMotorCompleted(_, _, false, true)).WillOnce([this]() { k_sem_give(&mDoneSem); });

        ASSERT_EQ(motor.deliver(0.05f, 90, 100), 0);
        waitForTimerStart();
        runUntilTimerStops(motor);

        // Act
        // Trigger a driver fault during the end-of-move coil hold window.
        const int64_t faultTs = k_uptime_get();
        triggerFault(motor);
        waitForCompletion();

        // Assert
        ASSERT_GE(mDriver.state.lastDisableTimestampMs, faultTs);
        EXPECT_LT(mDriver.state.lastDisableTimestampMs - faultTs, Motor::DRIVER_HOLD_TIME_MS / 2);
        expectDriverShutdown();
    }

    TEST(MicrostepModeTest, MicrostepDivisor_Should_ReturnExpectedDivisorsAndZeroForInvalidMode)
    {
        // Act & Assert
        EXPECT_EQ(microstepDivisor(MicrostepMode::Full), 1U);
        EXPECT_EQ(microstepDivisor(MicrostepMode::HalfNonCircular), 2U);
        EXPECT_EQ(microstepDivisor(MicrostepMode::Half), 2U);
        EXPECT_EQ(microstepDivisor(MicrostepMode::Quarter), 4U);
        EXPECT_EQ(microstepDivisor(MicrostepMode::Eighth), 8U);
        EXPECT_EQ(microstepDivisor(MicrostepMode::Sixteenth), 16U);
        EXPECT_EQ(microstepDivisor(MicrostepMode::ThirtySecond), 32U);
        EXPECT_EQ(microstepDivisor(static_cast<MicrostepMode>(0xFFU)), 0U);
    }

    TEST_F(MotorTest, DeliverRejectsInvalidPowerAndDriverWakeFailures)
    {
        // Arrange
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(0.0f), 0);

        // Act & Assert
        EXPECT_EQ(motor.deliver(1.0f, 50, 0), -EINVAL);
        EXPECT_EQ(motor.deliver(1.0f, 50, 151), -EINVAL);

        // Arrange
        mDriver.state.setVrefErr = -EIO;
        // Act & Assert
        EXPECT_EQ(motor.deliver(1.0f, 50, 70), -EIO);
        mDriver.state.setVrefErr = 0;

        // Arrange
        mDriver.state.setDirectionErr = -EIO;
        // Act & Assert
        EXPECT_EQ(motor.deliver(1.0f, 50, 70), -EIO);
        mDriver.state.setDirectionErr = 0;

        // Arrange
        mDriver.state.setSleepErr = -EIO;
        // Act & Assert
        EXPECT_EQ(motor.deliver(1.0f, 50, 70), -EIO);
        mDriver.state.setSleepErr = 0;

        // Arrange
        mDriver.state.setEnableErr = -EIO;
        // Act & Assert
        EXPECT_EQ(motor.deliver(1.0f, 50, 70), -EIO);
        mDriver.state.setEnableErr = 0;
    }

    TEST_F(MotorTest, SettleTaskHandlesEnableFaultIrqFailure)
    {
        // Arrange
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(0.0f), 0);

        mDriver.state.enableFaultIrqErr = -EIO;
        EXPECT_CALL(mCallback, onMotorCompleted(0.0f, 0.0f, false, true)).WillOnce([this]() { k_sem_give(&mDoneSem); });

        // Act
        ASSERT_EQ(motor.deliver(1.0f, 50, 70), 0);
        waitForCompletion();

        // Assert
        expectDriverShutdown();
    }

    TEST_F(MotorTest, SettingsLoadIgnoresInvalidSizeAndNonFiniteValues)
    {
        // Arrange
        // Save wrong-sized setting (2 bytes instead of sizeof(float))
        const uint16_t wrongSize = 42;
        ASSERT_EQ(settings_save_one("ib/plPos", &wrongSize, sizeof(wrongSize)), 0);

        // Act & Assert
        {
            Motor motor{mCallback, mDriver, mTimer};
            EXPECT_FALSE(motor.getPosition().has_value());
        }

        // Arrange: not a number, with a checksum that matches
        struct
        {
            float position;
            uint32_t crc;
        } stored = {std::numeric_limits<float>::quiet_NaN(), 0U};
        stored.crc = crc32_ieee(reinterpret_cast<const uint8_t *>(&stored.position), sizeof(stored.position));
        ASSERT_EQ(settings_save_one("ib/plPos", &stored, sizeof(stored)), 0);

        // Act & Assert
        {
            Motor motor{mCallback, mDriver, mTimer};
            EXPECT_FALSE(motor.getPosition().has_value());
        }
    }

    TEST_F(MotorTest, savedPosition_Should_NotLoad_When_ABitIsFlipped)
    {
        // Arrange
        {
            Motor motor{mCallback, mDriver, mTimer};
            ASSERT_EQ(motor.setPosition(100.0f), 0);
        }
        std::array<uint8_t, 8> saved{};
        ASSERT_EQ(settings_load_one("ib/plPos", saved.data(), saved.size()), static_cast<ssize_t>(saved.size()));
        {
            Motor reloaded{mCallback, mDriver, mTimer};
            ASSERT_TRUE(reloaded.getPosition().has_value());
        }

        for (size_t bit = 0U; bit < saved.size() * 8U; ++bit)
        {
            // Act
            std::array<uint8_t, 8> damaged = saved;
            damaged[bit / 8U] ^= static_cast<uint8_t>(1U << (bit % 8U));
            ASSERT_EQ(settings_save_one("ib/plPos", damaged.data(), damaged.size()), 0);
            Motor motor{mCallback, mDriver, mTimer};

            // Assert
            EXPECT_FALSE(motor.getPosition().has_value()) << "bit " << bit;
        }
    }
} // namespace
