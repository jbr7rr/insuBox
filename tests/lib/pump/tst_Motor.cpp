#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <pump/insubox/motor/Motor.h>
#include <zephyr/settings/settings.h>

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
    constexpr int STEPS_PER_UNIT_1_298 = 1090;
    constexpr int INDEXER_CYCLE_STEPS = 4 * static_cast<int>(microstepDivisor(MicrostepMode::Full));
    constexpr uint32_t INTERVAL_MIN_NS = 750000U;
    constexpr uint32_t INTERVAL_MAX_NS = 15000000U;
    constexpr uint32_t RAMP_START_INTERVAL_NS = 2U * INTERVAL_MIN_NS;
    constexpr uint32_t RAMP_MAX_STEPS = 160U * microstepDivisor(MicrostepMode::Full);

    K_THREAD_STACK_DEFINE(sCustomWorkqStack, 4096);

    int32_t expectedAlignedSteps(float units)
    {
        const double rawCycles = (static_cast<double>(units) * STEPS_PER_UNIT_1_298) / INDEXER_CYCLE_STEPS;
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
            ASSERT_TRUE(mTimer.isRunning());
            static_cast<IStepTimerCallback &>(motor).onStepTimerTick();
        }

        void runUntilTimerStops(Motor &motor, uint32_t maxTicks = 500000U)
        {
            for (uint32_t i = 0; i < maxTicks && mTimer.isRunning(); ++i)
            {
                static_cast<IStepTimerCallback &>(motor).onStepTimerTick();
            }
            ASSERT_FALSE(mTimer.isRunning());
        }

        void triggerFault(Motor &motor)
        {
            ASSERT_TRUE(mDriver.isFaultIrqEnabled());
            static_cast<IStepperDriverCallback &>(motor).onDriverFault();
        }

        void waitForTimerStart(int timeoutMs = 200)
        {
            ASSERT_EQ(mTimer.waitForStart(timeoutMs), 0);
        }

        void waitForCompletion(int timeoutMs = 200)
        {
            ASSERT_EQ(k_sem_take(&mDoneSem, K_MSEC(timeoutMs)), 0);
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
        Motor motor{mCallback, mDriver, mTimer};

        EXPECT_EQ(mDriver.getSetMicrostepCount(), 1U);
        EXPECT_EQ(mDriver.getLastMicrostep(), MicrostepMode::Full);
        EXPECT_FALSE(mDriver.isEnabled());
        EXPECT_TRUE(mDriver.isSleeping());
        EXPECT_FALSE(mDriver.isFaultIrqEnabled());
        EXPECT_FALSE(mTimer.isRunning());
        EXPECT_FALSE(motor.getPosition().has_value());
    }

    TEST_F(MotorTest, SetPosition_Should_AlignToIndexerCycleAndPersistAcrossReinstantiation)
    {
        const int32_t expectedSteps = expectedAlignedSteps(42.5f);
        const float expectedPos = static_cast<float>(expectedSteps) / STEPS_PER_UNIT_1_298;
        ASSERT_EQ(expectedSteps % INDEXER_CYCLE_STEPS, 0);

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
        ASSERT_TRUE(reloaded.getPosition().has_value());
        EXPECT_FLOAT_EQ(reloaded.getPosition().value(), expectedPos);
    }

    TEST_F(MotorTest, SetPosition_Should_RejectNonFiniteAndClearPositionShouldDeletePersistedSetting)
    {
        {
            Motor motor{mCallback, mDriver, mTimer};

            EXPECT_EQ(motor.setPosition(std::numeric_limits<float>::quiet_NaN()), -EINVAL);
            EXPECT_EQ(motor.setPosition(std::numeric_limits<float>::infinity()), -EINVAL);
            EXPECT_EQ(motor.setPosition(-std::numeric_limits<float>::infinity()), -EINVAL);
            EXPECT_FALSE(motor.getPosition().has_value());

            ASSERT_EQ(motor.setPosition(25.0f), 0);
            ASSERT_TRUE(motor.getPosition().has_value());

            motor.clearPosition();
            EXPECT_FALSE(motor.getPosition().has_value());
            EXPECT_EQ(motor.deliver(1.0f, 50, 100), -ENOENT);
        }

        mEventLog.clear();
        mDriver.reset();
        mTimer.reset();

        Motor reloaded{mCallback, mDriver, mTimer};
        EXPECT_FALSE(reloaded.getPosition().has_value());
    }

    TEST_F(MotorTest, DeliverAndMoveToPosition_Should_ValidateParametersRejectUnsetAndRejectWhenBusy)
    {
        Motor motor{mCallback, mDriver, mTimer};

        EXPECT_EQ(motor.deliver(1.0f, 50, 100), -ENOENT);
        EXPECT_EQ(motor.moveToPosition(1.0f, 50, 100), -ENOENT);
        EXPECT_EQ(mDriver.getEnableCount(), 0U);
        EXPECT_EQ(mTimer.getStartCount(), 0U);

        ASSERT_EQ(motor.setPosition(0.0f), 0);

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
        EXPECT_EQ(mDriver.getEnableCount(), 0U);
        EXPECT_EQ(mTimer.getStartCount(), 0U);

        ASSERT_EQ(motor.deliver(1.0f, 50, 100), 0);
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
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(0.0f), 0);

        EXPECT_CALL(mCallback, onMotorCompleted(_, _, false, false)).WillRepeatedly([this]() {
            k_sem_give(&mDoneSem);
        });

        const float targets[] = {1.0f, 2.0f, 3.0f, -0.25f, 5.0f};
        const int32_t expectedStepPositions[] = {1092, 2180, 3272, -272, 5452};

        for (size_t i = 0; i < 5; ++i)
        {
            ASSERT_EQ(motor.moveToPosition(targets[i], 70, 100), 0);
            waitForTimerStart();
            runUntilTimerStops(motor);
            waitForCompletion();

            EXPECT_EQ(mDriver.getSignedStepCount(), expectedStepPositions[i]);
            EXPECT_EQ(mDriver.getSignedStepCount() % INDEXER_CYCLE_STEPS, 0);
        }
    }

    TEST_F(MotorTest, EnableSequence_Should_ConfigureDriverWaitSettleCheckFaultEnableIrqThenStartTimer)
    {
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(0.0f), 0);
        mEventLog.clear();

        const int64_t callStartMs = k_uptime_get();
        ASSERT_EQ(motor.deliver(0.25f, 50, 100), 0);
        const int64_t callDurationMs = k_uptime_get() - callStartMs;
        EXPECT_LT(callDurationMs, 20);
        EXPECT_FALSE(mTimer.isRunning());

        waitForTimerStart();
        EXPECT_GE(mTimer.getLastStartTimestampMs() - mDriver.getLastEnableTimestampMs(), 25);

        const auto events = mEventLog.snapshot();
        const std::vector<std::string> expectedSequence = {
            "setVrefPwm(10000,3000)", "setDirection(true)", "setSleep(false)", "setEnable(true)",
            "isFaultActive",          "enableFaultIrq",     "isFaultActive",   "timer.start",
        };
        EXPECT_EQ(events, expectedSequence);

        EXPECT_CALL(mCallback, onMotorCompleted(_, _, true, false)).WillOnce([this]() { k_sem_give(&mDoneSem); });
        motor.stop();
        waitForCompletion();
    }

    TEST_F(MotorTest, EnableSequence_Should_AbortAndShutdownIfPreExistingFaultDetected)
    {
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(0.0f), 0);
        mEventLog.clear();
        mDriver.setFaultActive(true);

        EXPECT_CALL(mCallback, onMotorCompleted(0.0f, FloatNear(0.0f, 0.001f), false, true)).WillOnce([this]() {
            k_sem_give(&mDoneSem);
        });

        EXPECT_EQ(motor.deliver(1.0f, 50, 100), 0);
        waitForCompletion();

        EXPECT_EQ(mTimer.getStartCount(), 0U);
        EXPECT_FALSE(mDriver.isEnabled());
        EXPECT_TRUE(mDriver.isSleeping());
        EXPECT_FALSE(mDriver.isFaultIrqEnabled());
        EXPECT_EQ(mDriver.getLastPwmPulseNs(), 0U);

        const auto events = mEventLog.snapshot();
        EXPECT_EQ(findEventIndex(events, "enableFaultIrq"), events.size());
        const size_t faultCheckIdx = findEventIndex(events, "isFaultActive");
        ASSERT_LT(faultCheckIdx, events.size());
        expectSafeShutdownOrder(events, faultCheckIdx);
    }

    TEST_F(MotorTest, EnableSequence_Should_CatchFaultAssertedInEdgeRaceWindowAfterArmingIrq)
    {
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(5.0f), 0);
        const float preMovePos = motor.getPosition().value();
        mEventLog.clear();
        mDriver.setFaultActiveOnCall(2U);

        EXPECT_CALL(mCallback, onMotorCompleted(0.0f, FloatNear(preMovePos, 0.001f), false, true)).WillOnce([this]() {
            k_sem_give(&mDoneSem);
        });

        ASSERT_EQ(motor.deliver(1.0f, 50, 100), 0);
        waitForCompletion();

        EXPECT_EQ(mTimer.getStartCount(), 0U);
        EXPECT_FALSE(mDriver.isEnabled());
        EXPECT_TRUE(mDriver.isSleeping());
        EXPECT_FALSE(mDriver.isFaultIrqEnabled());
        EXPECT_EQ(mDriver.getLastPwmPulseNs(), 0U);

        const auto events = mEventLog.snapshot();
        const size_t armIdx = findEventIndex(events, "enableFaultIrq");
        ASSERT_LT(armIdx, events.size());
        const size_t postArmCheckIdx = findEventIndex(events, "isFaultActive", armIdx + 1U);
        ASSERT_LT(postArmCheckIdx, events.size());
        expectSafeShutdownOrder(events, postArmCheckIdx);
    }

    TEST_F(MotorTest, StopDuringStarting_Should_CancelSettleDisableDriverAndNotifyStopped)
    {
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(10.0f), 0);
        const float preMovePos = motor.getPosition().value();
        mEventLog.clear();

        EXPECT_CALL(mCallback, onMotorCompleted(0.0f, FloatNear(preMovePos, 0.001f), true, false)).WillOnce([this]() {
            k_sem_give(&mDoneSem);
        });

        ASSERT_EQ(motor.deliver(1.0f, 50, 100), 0);
        motor.stop();
        waitForCompletion();

        EXPECT_EQ(mTimer.getStartCount(), 0U);
        EXPECT_EQ(mDriver.getStepPulseCount(), 0U);
        EXPECT_FALSE(mDriver.isEnabled());
        EXPECT_TRUE(mDriver.isSleeping());
        EXPECT_FALSE(mDriver.isFaultIrqEnabled());
        EXPECT_EQ(mDriver.getLastPwmPulseNs(), 0U);

        const auto events = mEventLog.snapshot();
        const size_t enableIdx = findEventIndex(events, "setEnable(true)");
        ASSERT_LT(enableIdx, events.size());
        expectSafeShutdownOrder(events, enableIdx);
    }

    TEST_F(MotorTest, FaultIrqDuringStarting_Should_AbortWithoutStartingTimer)
    {
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(10.0f), 0);
        const float preMovePos = motor.getPosition().value();
        mEventLog.clear();

        mDriver.setOnEnableFaultIrqCallback(
            [&motor]() { static_cast<IStepperDriverCallback &>(motor).onDriverFault(); });

        EXPECT_CALL(mCallback, onMotorCompleted(0.0f, FloatNear(preMovePos, 0.001f), false, true)).WillOnce([this]() {
            k_sem_give(&mDoneSem);
        });

        ASSERT_EQ(motor.deliver(1.0f, 50, 100), 0);
        waitForCompletion();

        EXPECT_EQ(mTimer.getStartCount(), 0U);
        EXPECT_EQ(mDriver.getStepPulseCount(), 0U);
        EXPECT_FALSE(mDriver.isEnabled());
        EXPECT_TRUE(mDriver.isSleeping());
        EXPECT_FALSE(mDriver.isFaultIrqEnabled());
        EXPECT_EQ(mDriver.getLastPwmPulseNs(), 0U);
    }

    TEST_F(MotorTest, Deliver_LowSpeed_Should_StepConstantIntervalAndShutdownSafely)
    {
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(0.0f), 0);

        const int32_t expectedSteps = expectedAlignedSteps(1.0f);
        ASSERT_EQ(expectedSteps, 1092);
        const float expectedPos = static_cast<float>(expectedSteps) / STEPS_PER_UNIT_1_298;

        EXPECT_CALL(mCallback,
                    onMotorCompleted(FloatNear(expectedPos, 0.001f), FloatNear(expectedPos, 0.001f), false, false))
            .WillOnce([this]() { k_sem_give(&mDoneSem); });

        ASSERT_EQ(motor.deliver(1.0f, 90, 100), 0);
        waitForTimerStart();
        runUntilTimerStops(motor);
        waitForCompletion();

        EXPECT_EQ(mDriver.getStepPulseCount(), static_cast<uint32_t>(expectedSteps));
        EXPECT_EQ(mDriver.getSignedStepCount(), expectedSteps);

        const uint32_t expectedInterval = INTERVAL_MIN_NS + ((INTERVAL_MAX_NS - INTERVAL_MIN_NS) * 10U) / 100U;
        const auto &intervals = mTimer.getIntervalHistoryNs();
        ASSERT_EQ(intervals.size(), static_cast<size_t>(expectedSteps));
        for (uint32_t interval : intervals)
        {
            EXPECT_EQ(interval, expectedInterval);
        }

        const auto &pwmPulses = mDriver.getPwmPulseHistoryNs();
        ASSERT_EQ(pwmPulses.size(), 2U);
        EXPECT_EQ(pwmPulses[0], 3000U); // 100% power -> 30% of 10000 ns
        EXPECT_EQ(pwmPulses[1], 0U);

        const auto events = mEventLog.snapshot();
        const size_t timerStopIdx = findEventIndex(events, "timer.stop");
        ASSERT_LT(timerStopIdx, events.size());
        expectSafeShutdownOrder(events, timerStopIdx);

        EXPECT_FALSE(mDriver.isEnabled());
        EXPECT_TRUE(mDriver.isSleeping());
        EXPECT_FALSE(mDriver.isFaultIrqEnabled());

        // Verify persisted in NVS
        Motor reloaded{mCallback, mDriver, mTimer};
        ASSERT_TRUE(reloaded.getPosition().has_value());
        EXPECT_NEAR(reloaded.getPosition().value(), expectedPos, 0.001f);
    }

    TEST_F(MotorTest, MoveToPosition_HighSpeed_Should_RampSmoothlyPerStepToTargetInterval)
    {
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(10.0f), 0);

        EXPECT_CALL(mCallback, onMotorCompleted(FloatNear(-1.0f, 0.01f), FloatNear(9.0f, 0.01f), false, false))
            .WillOnce([this]() { k_sem_give(&mDoneSem); });

        ASSERT_EQ(motor.moveToPosition(9.0f, 100, 110), 0);
        waitForTimerStart();
        EXPECT_FALSE(mDriver.isDirectionForward());
        ASSERT_EQ(mDriver.getPwmPulseHistoryNs().size(), 1U);
        EXPECT_EQ(mDriver.getPwmPulseHistoryNs()[0], 3300U); // 110% power -> 33% of 10000 ns

        runUntilTimerStops(motor);
        waitForCompletion();

        const int32_t expectedDelta = expectedAlignedSteps(10.0f) - expectedAlignedSteps(9.0f);
        const auto &intervals = mTimer.getIntervalHistoryNs();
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
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(0.0f), 0);

        EXPECT_CALL(mCallback, onMotorCompleted(_, _, false, false)).WillOnce([this]() { k_sem_give(&mDoneSem); });

        ASSERT_EQ(motor.deliver(1.0f, 97, 100), 0);
        waitForTimerStart();
        runUntilTimerStops(motor);
        waitForCompletion();

        const uint32_t targetInterval = INTERVAL_MIN_NS + ((INTERVAL_MAX_NS - INTERVAL_MIN_NS) * 3U) / 100U;
        const auto &intervals = mTimer.getIntervalHistoryNs();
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
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(0.0f), 0);

        const int32_t expectedSteps = expectedAlignedSteps(0.05f); // 56 steps < 160 ramp steps
        ASSERT_LT(static_cast<uint32_t>(expectedSteps), RAMP_MAX_STEPS);
        const float expectedPos = static_cast<float>(expectedSteps) / STEPS_PER_UNIT_1_298;

        EXPECT_CALL(mCallback,
                    onMotorCompleted(FloatNear(expectedPos, 0.001f), FloatNear(expectedPos, 0.001f), false, false))
            .WillOnce([this]() { k_sem_give(&mDoneSem); });

        ASSERT_EQ(motor.deliver(0.05f, 100, 100), 0);
        waitForTimerStart();
        runUntilTimerStops(motor);
        waitForCompletion();

        const auto &intervals = mTimer.getIntervalHistoryNs();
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

        const float expectedNewPos = static_cast<float>(initialSteps - STEPS_TAKEN) / STEPS_PER_UNIT_1_298;
        const float expectedDelivered = expectedNewPos - (static_cast<float>(initialSteps) / STEPS_PER_UNIT_1_298);

        EXPECT_CALL(mCallback, onMotorCompleted(FloatNear(expectedDelivered, 0.001f), FloatNear(expectedNewPos, 0.001f),
                                                true, false))
            .WillOnce([this]() { k_sem_give(&mDoneSem); });

        motor.stop();
        EXPECT_FALSE(mTimer.isRunning());
        waitForCompletion();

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
        const uint32_t pulsesBeforeFault = mDriver.getStepPulseCount();
        const float expectedPos = static_cast<float>(initialSteps - STEPS_BEFORE_FAULT) / STEPS_PER_UNIT_1_298;
        const float expectedDelivered = expectedPos - preMovePos;

        EXPECT_CALL(mCallback,
                    onMotorCompleted(FloatNear(expectedDelivered, 0.001f), FloatNear(expectedPos, 0.001f), false, true))
            .WillOnce([this]() { k_sem_give(&mDoneSem); });

        triggerFault(motor);
        EXPECT_FALSE(mTimer.isRunning());
        EXPECT_FALSE(mDriver.isFaultIrqEnabled());

        // Spurious late step tick arriving after fault must be ignored completely.
        static_cast<IStepTimerCallback &>(motor).onStepTimerTick();
        EXPECT_EQ(mDriver.getStepPulseCount(), pulsesBeforeFault);

        waitForCompletion();

        ASSERT_TRUE(motor.getPosition().has_value());
        EXPECT_NEAR(motor.getPosition().value(), expectedPos, 0.001f);
        EXPECT_FALSE(mDriver.isEnabled());
        EXPECT_TRUE(mDriver.isSleeping());
        EXPECT_EQ(mDriver.getLastPwmPulseNs(), 0U);

        // NVS persists the actual pulsed position; reload re-aligns to the nearest 4-step
        // indexer boundary (<= 2 full steps ~= 0.002 U).
        const float expectedReloadedPos = static_cast<float>(expectedAlignedSteps(expectedPos)) / STEPS_PER_UNIT_1_298;
        Motor reloaded{mCallback, mDriver, mTimer};
        ASSERT_TRUE(reloaded.getPosition().has_value());
        EXPECT_NEAR(reloaded.getPosition().value(), expectedReloadedPos, 0.001f);
    }

    TEST_F(MotorTest, MoveToPosition_ZeroDelta_Should_CompleteWithoutEnergizingDriverOrWritingNvs)
    {
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(10.0f), 0);
        const float currentPos = motor.getPosition().value();
        // Delete persisted NVS key while RAM position stays 10.0 so we can verify no flash write occurs.
        ASSERT_EQ(settings_delete("ib/plPos"), 0);
        mEventLog.clear();

        EXPECT_CALL(mCallback, onMotorCompleted(0.0f, FloatNear(currentPos, 0.001f), false, false)).WillOnce([this]() {
            k_sem_give(&mDoneSem);
        });

        ASSERT_EQ(motor.moveToPosition(10.0f, 100, 100), 0);
        waitForCompletion();

        EXPECT_EQ(mDriver.getEnableCount(), 0U);
        EXPECT_EQ(mTimer.getStartCount(), 0U);
        EXPECT_EQ(mDriver.getStepPulseCount(), 0U);

        Motor reloaded{mCallback, mDriver, mTimer};
        EXPECT_FALSE(reloaded.getPosition().has_value());
    }

    TEST_F(MotorTest, TimerStartFailure_Should_CleanupDriverMaskFaultIrqZeroVrefAndRemainIdle)
    {
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(0.0f), 0);
        mEventLog.clear();
        mTimer.setStartErr(-EIO);

        EXPECT_CALL(mCallback, onMotorCompleted(0.0f, FloatNear(0.0f, 0.001f), false, true)).WillOnce([this]() {
            k_sem_give(&mDoneSem);
        });

        ASSERT_EQ(motor.deliver(1.0f, 50, 100), 0);
        waitForCompletion();
        EXPECT_FALSE(mDriver.isEnabled());
        EXPECT_TRUE(mDriver.isSleeping());
        EXPECT_FALSE(mDriver.isFaultIrqEnabled());
        EXPECT_EQ(mDriver.getLastPwmPulseNs(), 0U);

        const auto events = mEventLog.snapshot();
        const size_t startIdx = findEventIndex(events, "timer.start");
        ASSERT_LT(startIdx, events.size());
        expectSafeShutdownOrder(events, startIdx);

        // Motor returned to Idle, so a subsequent move succeeds once error clears.
        mTimer.setStartErr(0);
        ASSERT_EQ(motor.deliver(0.05f, 50, 100), 0);
        waitForTimerStart();
        EXPECT_CALL(mCallback, onMotorCompleted(_, _, false, false)).WillOnce([this]() { k_sem_give(&mDoneSem); });
        runUntilTimerStops(motor);
        waitForCompletion();
    }

    TEST_F(MotorTest, TimerScheduleNextFailure_Should_StopCleanupAndReportPartialPosition)
    {
        Motor motor{mCallback, mDriver, mTimer};
        ASSERT_EQ(motor.setPosition(50.0f), 0);
        const int32_t initialSteps = expectedAlignedSteps(50.0f);
        const float preMovePos = motor.getPosition().value();
        constexpr int32_t FAIL_AT_CALL = 5;
        mTimer.setScheduleNextErr(-EIO, static_cast<uint32_t>(FAIL_AT_CALL));

        const float expectedPos = static_cast<float>(initialSteps + FAIL_AT_CALL) / STEPS_PER_UNIT_1_298;
        const float expectedDelivered = expectedPos - preMovePos;
        EXPECT_CALL(mCallback,
                    onMotorCompleted(FloatNear(expectedDelivered, 0.001f), FloatNear(expectedPos, 0.001f), false, true))
            .WillOnce([this]() { k_sem_give(&mDoneSem); });

        ASSERT_EQ(motor.deliver(1.0f, 90, 100), 0);
        waitForTimerStart();
        runUntilTimerStops(motor, 20);
        waitForCompletion();

        EXPECT_FALSE(mDriver.isEnabled());
        EXPECT_TRUE(mDriver.isSleeping());
        EXPECT_FALSE(mDriver.isFaultIrqEnabled());
        EXPECT_EQ(mDriver.getLastPwmPulseNs(), 0U);
        ASSERT_TRUE(motor.getPosition().has_value());
        EXPECT_NEAR(motor.getPosition().value(), expectedPos, 0.001f);

        Motor reloaded{mCallback, mDriver, mTimer};
        ASSERT_TRUE(reloaded.getPosition().has_value());
        EXPECT_NEAR(reloaded.getPosition().value(), expectedPos, 0.001f);
    }

    TEST_F(MotorTest, Destructor_Should_StopTimerDisableDriverAndCancelPendingWorkSafely)
    {
        EXPECT_CALL(mCallback, onMotorCompleted(_, _, _, _)).Times(0);

        {
            Motor motor{mCallback, mDriver, mTimer};
            ASSERT_EQ(motor.setPosition(100.0f), 0);
            ASSERT_EQ(motor.moveToPosition(10.0f, 100, 110), 0);
            waitForTimerStart();
            tickStep(motor);
            tickStep(motor);
        }

        EXPECT_FALSE(mTimer.isRunning());
        EXPECT_FALSE(mDriver.isFaultIrqEnabled());
        EXPECT_FALSE(mDriver.isEnabled());
        EXPECT_TRUE(mDriver.isSleeping());
        EXPECT_EQ(mDriver.getLastPwmPulseNs(), 0U);

        k_sleep(K_MSEC(50));
    }

    TEST_F(MotorTest, DestructorDuringStarting_Should_CancelSettleAndDisableDriverSafely)
    {
        EXPECT_CALL(mCallback, onMotorCompleted(_, _, _, _)).Times(0);

        {
            Motor motor{mCallback, mDriver, mTimer};
            ASSERT_EQ(motor.setPosition(100.0f), 0);
            ASSERT_EQ(motor.moveToPosition(10.0f, 100, 110), 0);
        }

        EXPECT_EQ(mTimer.getStartCount(), 0U);
        EXPECT_FALSE(mDriver.isFaultIrqEnabled());
        EXPECT_FALSE(mDriver.isEnabled());
        EXPECT_TRUE(mDriver.isSleeping());
        EXPECT_EQ(mDriver.getLastPwmPulseNs(), 0U);

        k_sleep(K_MSEC(50));
        EXPECT_EQ(mTimer.getStartCount(), 0U);
    }

    TEST_F(MotorTest, CustomWorkQueue_Should_RunSettleAndCompletionOnInjectedQueue)
    {
        struct k_work_q customQueue = {};
        k_work_queue_init(&customQueue);
        const struct k_work_queue_config cfg = {.name = "tst_motor_wq", .no_yield = false, .essential = false};
        k_work_queue_start(&customQueue, sCustomWorkqStack, K_THREAD_STACK_SIZEOF(sCustomWorkqStack), -2, &cfg);

        k_tid_t callbackThread = nullptr;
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

        EXPECT_EQ(callbackThread, k_work_queue_thread_get(&customQueue));
        (void)k_work_queue_stop(&customQueue, K_MSEC(200));
    }

    TEST(MicrostepModeTest, MicrostepDivisor_Should_ReturnExpectedDivisorsAndZeroForInvalidMode)
    {
        EXPECT_EQ(microstepDivisor(MicrostepMode::Full), 1U);
        EXPECT_EQ(microstepDivisor(MicrostepMode::HalfNonCircular), 2U);
        EXPECT_EQ(microstepDivisor(MicrostepMode::Half), 2U);
        EXPECT_EQ(microstepDivisor(MicrostepMode::Quarter), 4U);
        EXPECT_EQ(microstepDivisor(MicrostepMode::Eighth), 8U);
        EXPECT_EQ(microstepDivisor(MicrostepMode::Sixteenth), 16U);
        EXPECT_EQ(microstepDivisor(MicrostepMode::ThirtySecond), 32U);
        EXPECT_EQ(microstepDivisor(static_cast<MicrostepMode>(0xFFFFU)), 0U);
    }
} // namespace
