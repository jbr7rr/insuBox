#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <pump/insubox/motor/Motor.h>
#include <zephyr/settings/settings.h>

#include <cmath>
#include <cstdint>

#include "mocks/FakeMotorHardware.h"
#include "mocks/MockMotorCallback.h"

using namespace ::testing;

namespace
{
    constexpr int STEPS_PER_UNIT_1_298 = 1090;
    constexpr uint64_t INTERVAL_MIN_NS = 750000;
    constexpr uint64_t INTERVAL_MAX_NS = 15000000;
    constexpr uint64_t RAMP_START_INTERVAL_NS = 2 * INTERVAL_MIN_NS;
    constexpr uint8_t RAMP_STEPS = 8;

    class MotorTest : public ::testing::Test
    {
    protected:
        FakeMotorHardware mHw;
        MockMotorCallback mCallback;
        const struct device *mCtrlDev = DEVICE_DT_GET(DT_ALIAS(stepper));
        const struct device *mDrvDev = DEVICE_DT_GET(DT_ALIAS(stepper_drv));

        void SetUp() override
        {
            settings_subsys_init();
            settings_delete("ib/plPos");
            mHw.reset();
        }

        void TearDown() override
        {
            k_sleep(K_MSEC(5));
        }
    };

    TEST_F(MotorTest, Constructor_Should_StopControllerRegisterCallbacksAndSetMicrostep)
    {
        Motor motor{mCallback};

        EXPECT_EQ(fake_stepper_ctrl_stop_fake.call_count, 1U);
        EXPECT_TRUE(mHw.wasStopCalledBeforeEventCb());
        EXPECT_TRUE(mHw.hasCtrlEventCb());
        EXPECT_TRUE(mHw.hasDrvEventCb());
        EXPECT_EQ(fake_stepper_driver_set_micro_step_res_fake.call_count, 1U);
        EXPECT_EQ(fake_stepper_driver_set_micro_step_res_fake.arg1_val, STEPPER_MICRO_STEP_1);
        EXPECT_FALSE(motor.getPosition().has_value());
    }

    TEST_F(MotorTest, SetPosition_Should_UpdateReferenceAndPersistAcrossReinstantiation)
    {
        {
            Motor motor{mCallback};
            EXPECT_EQ(motor.setPosition(42.5f), 0);
            ASSERT_TRUE(motor.getPosition().has_value());
            EXPECT_FLOAT_EQ(motor.getPosition().value(), 42.5f);
            EXPECT_EQ(mHw.getActualPosition(), static_cast<int32_t>(std::round(42.5f * STEPS_PER_UNIT_1_298)));
        }

        mHw.reset();
        Motor reloaded{mCallback};
        ASSERT_TRUE(reloaded.getPosition().has_value());
        EXPECT_FLOAT_EQ(reloaded.getPosition().value(), 42.5f);
        EXPECT_EQ(mHw.getActualPosition(), static_cast<int32_t>(std::round(42.5f * STEPS_PER_UNIT_1_298)));
    }

    TEST_F(MotorTest, Deliver_Should_RejectWhenPositionNotSet)
    {
        Motor motor{mCallback};

        EXPECT_EQ(motor.deliver(1.0f, 50, 100), -ENOENT);
        EXPECT_EQ(fake_stepper_driver_enable_fake.call_count, 0U);
        EXPECT_EQ(fake_stepper_ctrl_move_by_fake.call_count, 0U);
    }

    TEST_F(MotorTest, Deliver_Should_RejectInvalidParameters)
    {
        Motor motor{mCallback};
        ASSERT_EQ(motor.setPosition(0.0f), 0);

        EXPECT_EQ(motor.deliver(-1.0f, 50, 100), -EINVAL);
        EXPECT_EQ(motor.deliver(1.0f, 0, 100), -EINVAL);
        EXPECT_EQ(motor.deliver(1.0f, 101, 100), -EINVAL);
        EXPECT_EQ(motor.deliver(1.0f, 50, 0), -EINVAL);
        EXPECT_EQ(motor.deliver(1.0f, 50, 151), -EINVAL);
        EXPECT_EQ(fake_stepper_driver_enable_fake.call_count, 0U);
        EXPECT_EQ(fake_stepper_ctrl_move_by_fake.call_count, 0U);
    }

    TEST_F(MotorTest, Deliver_LowSpeed_Should_WaitSettleTimeAndNotScheduleRamp)
    {
        Motor motor{mCallback};
        ASSERT_EQ(motor.setPosition(0.0f), 0);

        EXPECT_EQ(motor.deliver(1.0f, 90, 100), 0);
        EXPECT_EQ(fake_stepper_driver_enable_fake.call_count, 1U);
        EXPECT_EQ(fake_stepper_ctrl_move_by_fake.call_count, 1U);
        EXPECT_EQ(fake_stepper_ctrl_move_by_fake.arg1_val, STEPS_PER_UNIT_1_298);
        EXPECT_GE(mHw.getMoveTimestampMs() - mHw.getEnableTimestampMs(), 25);

        const auto pwmHistory = mHw.getPwmPulseCyclesHistory();
        ASSERT_EQ(pwmHistory.size(), 1U);
        EXPECT_EQ(pwmHistory[0], 300U); // 100% power -> 30% of 1000 cycles

        k_sleep(K_MSEC(220));
        const auto intervals = mHw.getIntervalHistory();
        const uint64_t expectedInterval = INTERVAL_MIN_NS + ((INTERVAL_MAX_NS - INTERVAL_MIN_NS) * 10) / 100;
        ASSERT_EQ(intervals.size(), 1U);
        EXPECT_EQ(intervals[0], expectedInterval);
    }

    TEST_F(MotorTest, MoveToPosition_HighSpeed_Should_RampThroughWorkSchedulerToTarget)
    {
        Motor motor{mCallback};
        ASSERT_EQ(motor.setPosition(300.0f), 0);

        EXPECT_EQ(motor.moveToPosition(10.0f, 100, 110), 0);
        EXPECT_EQ(fake_stepper_ctrl_move_to_fake.call_count, 1U);
        EXPECT_EQ(fake_stepper_ctrl_move_to_fake.arg1_val, 10 * STEPS_PER_UNIT_1_298);
        const auto pwmHistory = mHw.getPwmPulseCyclesHistory();
        ASSERT_EQ(pwmHistory.size(), 1U);
        EXPECT_EQ(pwmHistory[0], 330U); // 110% power -> 33% of 1000 cycles

        // Wait for all 8 workqueue ramp steps (8 * 20 ms = 160 ms) plus margin.
        k_sleep(K_MSEC(260));
        const auto intervals = mHw.getIntervalHistory();
        ASSERT_EQ(intervals.size(), static_cast<size_t>(RAMP_STEPS + 1));
        EXPECT_EQ(intervals.front(), RAMP_START_INTERVAL_NS);
        EXPECT_EQ(intervals.back(), INTERVAL_MIN_NS);

        for (size_t i = 1; i < intervals.size(); ++i)
        {
            EXPECT_LT(intervals[i], intervals[i - 1]);
        }

        // Verify ramp workqueue self-terminates cleanly after reaching target.
        k_sleep(K_MSEC(100));
        EXPECT_EQ(mHw.getIntervalHistory().size(), static_cast<size_t>(RAMP_STEPS + 1));
    }

    TEST_F(MotorTest, Ramp_Should_CancelOnEarlyCompletionAndNotifyCallback)
    {
        Motor motor{mCallback};
        ASSERT_EQ(motor.setPosition(300.0f), 0);
        ASSERT_EQ(motor.moveToPosition(10.0f, 100, 110), 0);

        k_sleep(K_MSEC(50));
        mHw.setIsMoving(false);
        mHw.setActualPosition(10 * STEPS_PER_UNIT_1_298);

        EXPECT_CALL(mCallback, onMotorCompleted(FloatNear(-290.0f, 0.01f), FloatNear(10.0f, 0.01f), false, false))
            .Times(1);
        ASSERT_TRUE(mHw.hasCtrlEventCb());
        mHw.triggerCtrlEvent(mCtrlDev, STEPPER_CTRL_EVENT_STEPS_COMPLETED);

        EXPECT_EQ(fake_stepper_driver_disable_fake.call_count, 1U);
        const auto pwmHistory = mHw.getPwmPulseCyclesHistory();
        ASSERT_GE(pwmHistory.size(), 2U);
        EXPECT_EQ(pwmHistory.back(), 0U);

        const size_t countAfterCompletion = mHw.getIntervalHistory().size();
        EXPECT_LT(countAfterCompletion, static_cast<size_t>(RAMP_STEPS + 1));

        k_sleep(K_MSEC(200));
        EXPECT_EQ(mHw.getIntervalHistory().size(), countAfterCompletion);
    }

    TEST_F(MotorTest, Ramp_Should_CancelOnStopAndReportStopped)
    {
        Motor motor{mCallback};
        ASSERT_EQ(motor.setPosition(100.0f), 0);
        ASSERT_EQ(motor.moveToPosition(10.0f, 100, 110), 0);

        k_sleep(K_MSEC(50));
        motor.stop();
        EXPECT_EQ(fake_stepper_ctrl_stop_fake.call_count, 2U); // init + stop

        const size_t countAfterStop = mHw.getIntervalHistory().size();
        EXPECT_LT(countAfterStop, static_cast<size_t>(RAMP_STEPS + 1));

        k_sleep(K_MSEC(200));
        EXPECT_EQ(mHw.getIntervalHistory().size(), countAfterStop);

        mHw.setIsMoving(false);
        mHw.setActualPosition(80 * STEPS_PER_UNIT_1_298);
        EXPECT_CALL(mCallback, onMotorCompleted(FloatNear(-20.0f, 0.01f), FloatNear(80.0f, 0.01f), true, false))
            .Times(1);
        mHw.triggerCtrlEvent(mCtrlDev, STEPPER_CTRL_EVENT_STOPPED);
    }

    TEST_F(MotorTest, Ramp_Should_SelfTerminateWhenControllerReportsNotMoving)
    {
        Motor motor{mCallback};
        ASSERT_EQ(motor.setPosition(100.0f), 0);
        ASSERT_EQ(motor.moveToPosition(10.0f, 100, 110), 0);

        k_sleep(K_MSEC(45));
        mHw.setIsMoving(false);
        k_sleep(K_MSEC(35));
        const size_t settledCount = mHw.getIntervalHistory().size();
        EXPECT_LT(settledCount, static_cast<size_t>(RAMP_STEPS + 1));

        k_sleep(K_MSEC(180));
        EXPECT_EQ(mHw.getIntervalHistory().size(), settledCount);
    }

    TEST_F(MotorTest, DriverFaultCallback_Should_CancelRampDisableAndNotifyError)
    {
        Motor motor{mCallback};
        ASSERT_EQ(motor.setPosition(100.0f), 0);
        ASSERT_EQ(motor.moveToPosition(10.0f, 100, 110), 0);

        k_sleep(K_MSEC(50));
        EXPECT_CALL(mCallback, onMotorCompleted(0.0f, FloatNear(100.0f, 0.01f), false, true)).Times(1);
        ASSERT_TRUE(mHw.hasDrvEventCb());
        mHw.triggerDrvEvent(mDrvDev, STEPPER_EVENT_FAULT_DETECTED);

        EXPECT_EQ(fake_stepper_driver_disable_fake.call_count, 1U);
        const auto pwmHistory = mHw.getPwmPulseCyclesHistory();
        ASSERT_GE(pwmHistory.size(), 2U);
        EXPECT_EQ(pwmHistory.back(), 0U);

        const size_t countAfterFault = mHw.getIntervalHistory().size();
        k_sleep(K_MSEC(200));
        EXPECT_EQ(mHw.getIntervalHistory().size(), countAfterFault);
    }

    TEST_F(MotorTest, MoveFailure_Should_CancelRampAndCleanupDriverAndVref)
    {
        Motor motor{mCallback};
        ASSERT_EQ(motor.setPosition(100.0f), 0);

        fake_stepper_ctrl_move_to_fake.custom_fake = nullptr;
        fake_stepper_ctrl_move_to_fake.return_val = -EBUSY;

        EXPECT_EQ(motor.moveToPosition(10.0f, 100, 110), -EBUSY);
        EXPECT_EQ(fake_stepper_driver_disable_fake.call_count, 1U);
        const auto pwmHistory = mHw.getPwmPulseCyclesHistory();
        ASSERT_EQ(pwmHistory.size(), 2U);
        EXPECT_EQ(pwmHistory[1], 0U);

        k_sleep(K_MSEC(200));
        EXPECT_EQ(mHw.getIntervalHistory().size(), 1U);
    }

    TEST_F(MotorTest, Destructor_Should_CancelActiveRampSafely)
    {
        {
            Motor motor{mCallback};
            ASSERT_EQ(motor.setPosition(100.0f), 0);
            ASSERT_EQ(motor.moveToPosition(10.0f, 100, 110), 0);
            k_sleep(K_MSEC(45));
        }

        const size_t countAfterDestroy = mHw.getIntervalHistory().size();
        EXPECT_LT(countAfterDestroy, static_cast<size_t>(RAMP_STEPS + 1));

        k_sleep(K_MSEC(220));
        EXPECT_EQ(mHw.getIntervalHistory().size(), countAfterDestroy);
    }
} // namespace
