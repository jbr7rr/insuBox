#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <pump/insubox/InsuBoxDevice.h>
#include <zephyr/settings/settings.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "mocks/FakeMotorHardware.h"
#include "mocks/MockPosSensor.h"
#include "mocks/MockPumpDeviceCallback.h"

using namespace ::testing;

namespace
{
    constexpr uint32_t EXPECTED_PRIME_VREF_PULSE_NS = (60U * 41U * 10000U) / 10000U; // 60% power
#ifdef CONFIG_IB_PUMP_INSUBOX_MOTOR_M3_1_298
    constexpr uint32_t EXPECTED_PRIME_INTERVAL_MAX_NS = 15000000U;
#elif defined(CONFIG_IB_PUMP_INSUBOX_MOTOR_M3_1_50)
    constexpr uint32_t EXPECTED_PRIME_INTERVAL_MAX_NS = 90000000U;
#else
#error "No motor configuration selected"
#endif
    constexpr uint32_t EXPECTED_PRIME_TARGET_INTERVAL_NS =
        750000U +
        static_cast<uint32_t>((static_cast<uint64_t>(EXPECTED_PRIME_INTERVAL_MAX_NS - 750000U) * (100U - 90U)) / 100U);

    class TestableInsuBoxDevice : public InsuBoxDevice
    {
    public:
        TestableInsuBoxDevice(IPumpDeviceCallback &cb, IStepperDriver &driver, IStepTimer &timer, IPosSensor &sensor)
            : InsuBoxDevice(cb, driver, timer, sensor, k_sys_work_q)
        {
        }

        void startPrime()
        {
            onPrimeRequest();
        }

        void startRetract()
        {
            onRetractRequest();
        }

        void stop()
        {
            onStopBolusRequest();
        }

        int setMotorPosition(float pos)
        {
            return motor().setPosition(pos);
        }

        void clearMotorPosition()
        {
            motor().clearPosition();
        }

        void tickStep()
        {
            motor().onStepTimerTick();
        }

        void triggerFault()
        {
            motor().onDriverFault();
        }
    };

    class InsuBoxDevicePrimeTest : public ::testing::Test
    {
    protected:
        FakeMotorEventLog mEventLog;
        FakeStepperDriver mDriver{mEventLog};
        FakeStepTimer mTimer{mEventLog};
        NiceMock<MockPosSensor> mPosSensor;
        NiceMock<MockPumpDeviceCallback> mCallback;

        void SetUp() override
        {
            settings_subsys_init();
            settings_delete("ib/plPos");
            mEventLog.clear();
            mDriver.reset();
            mTimer.reset();
            ON_CALL(mPosSensor, isCalibrated()).WillByDefault(Return(true));
        }

        void TearDown() override
        {
            k_sleep(K_MSEC(5));
        }

        void runOneMotorStep(TestableInsuBoxDevice &device, uint32_t maxTicks = 50000U)
        {
            ASSERT_EQ(mTimer.waitForStart(500), 0);
            for (uint32_t i = 0; i < maxTicks && mTimer.state.running; ++i)
            {
                device.tickStep();
            }
            ASSERT_FALSE(mTimer.state.running);
        }

        bool waitForIdle(const TestableInsuBoxDevice &device, int timeoutMs = 2500)
        {
            const int stepMs = 10;
            const int maxIters = timeoutMs / stepMs;
            for (int i = 0; i < maxIters; ++i)
            {
                if (std::strcmp(device.getStateName(), "IDLE") == 0)
                {
                    return true;
                }
                k_sleep(K_MSEC(stepMs));
            }
            return std::strcmp(device.getStateName(), "IDLE") == 0;
        }
    };
} // namespace

TEST_F(InsuBoxDevicePrimeTest, ManualStopMidStepSettlesAndSyncsPosition)
{
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(0.0f), 0);

    uint16_t z2 = 20000;
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly([&]() -> std::optional<PosSensorReading> {
        const PosSensorReading r = {20000, 20000, 18500, z2};
        z2 = static_cast<uint16_t>(z2 + 100);
        return r;
    });
    EXPECT_CALL(mPosSensor, getPosition()).WillOnce(Return(2.35f));

    device.startPrime();
    runOneMotorStep(device);
    runOneMotorStep(device);

    // Start step 3 and stop mid-step after 50 pulses (mid-step for both 1:298 and 1:50)
    ASSERT_EQ(mTimer.waitForStart(500), 0);
    for (uint32_t i = 0; i < 50U && mTimer.state.running; ++i)
    {
        device.tickStep();
    }
    ASSERT_TRUE(mTimer.state.running);

    device.stop();
    EXPECT_FALSE(mTimer.state.running);
    EXPECT_STREQ(device.getStateName(), "PRIMING");

    ASSERT_TRUE(waitForIdle(device));
    EXPECT_EQ(mTimer.state.startCount, 3U);

    const auto pos = device.getMotorPosition();
    ASSERT_TRUE(pos.has_value());
    EXPECT_NEAR(pos.value(), 2.35f, 0.01f);
}

TEST_F(InsuBoxDevicePrimeTest, ManualStopBetweenStepsDoesNotStartAnotherStep)
{
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(0.0f), 0);

    uint16_t z2 = 20000;
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly([&]() -> std::optional<PosSensorReading> {
        const PosSensorReading r = {20000, 20000, 18500, z2};
        z2 = static_cast<uint16_t>(z2 + 120);
        return r;
    });
    EXPECT_CALL(mPosSensor, getPosition()).WillOnce(Return(1.15f));

    device.startPrime();
    runOneMotorStep(device);

    // Wait briefly so completionTask finishes, while still inside the 50 ms inter-step delay
    k_sleep(K_MSEC(10));
    ASSERT_FALSE(mTimer.state.running);
    ASSERT_STREQ(device.getStateName(), "PRIMING");

    device.stop();
    ASSERT_TRUE(waitForIdle(device));

    EXPECT_EQ(mTimer.state.startCount, 1U);
    const auto pos = device.getMotorPosition();
    ASSERT_TRUE(pos.has_value());
    EXPECT_NEAR(pos.value(), 1.15f, 0.01f);
}

TEST_F(InsuBoxDevicePrimeTest, AdvancesPastClampedZeroWithoutFalseStall)
{
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(0.0f), 0);

    // Simulate filled reservoir pushed ~7 U below 0 U: getPosition() stays 0.0f during travel,
    // while raw readings shift by 8.0 G (80 scaled units) per 1.0 U step.
    uint16_t z2 = 20500;
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly([&]() -> std::optional<PosSensorReading> {
        const PosSensorReading r = {20000, 20000, 18500, z2};
        z2 = static_cast<uint16_t>(z2 + 80);
        return r;
    });
    EXPECT_CALL(mPosSensor, getPosition()).WillOnce(Return(1.40f));

    device.startPrime();
    for (int step = 0; step < 8; ++step)
    {
        runOneMotorStep(device);
    }

    k_sleep(K_MSEC(10));
    EXPECT_STREQ(device.getStateName(), "PRIMING");

    device.stop();
    ASSERT_TRUE(waitForIdle(device));

    EXPECT_EQ(mTimer.state.startCount, 8U);
    const auto pos = device.getMotorPosition();
    ASSERT_TRUE(pos.has_value());
    EXPECT_NEAR(pos.value(), 1.40f, 0.01f);
}

TEST_F(InsuBoxDevicePrimeTest, SkipsMotorSyncWhenStoppedAtClampedZero)
{
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(0.0f), 0);

    uint16_t z2 = 20500;
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly([&]() -> std::optional<PosSensorReading> {
        const PosSensorReading r = {20000, 20000, 18500, z2};
        z2 = static_cast<uint16_t>(z2 + 80);
        return r;
    });
    EXPECT_CALL(mPosSensor, getPosition()).WillOnce(Return(0.0f));

    device.startPrime();
    runOneMotorStep(device);
    runOneMotorStep(device);

    k_sleep(K_MSEC(10));
    device.stop();
    ASSERT_TRUE(waitForIdle(device));

    const auto pos = device.getMotorPosition();
    ASSERT_TRUE(pos.has_value());
    EXPECT_NEAR(pos.value(), 2.0f, 0.02f);
}

TEST_F(InsuBoxDevicePrimeTest, StallGuardStopsAfterTwoConsecutiveLowDeltas)
{
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(5.0f), 0);

    // Baseline reading, then 2 consecutive stalled readings (delta = 5.0 and 4.0 < 12.0)
    EXPECT_CALL(mPosSensor, readRawValues())
        .WillOnce(Return(PosSensorReading{20000, 20000, 18500, 21000}))
        .WillOnce(Return(PosSensorReading{20000, 20000, 18500, 21005}))
        .WillOnce(Return(PosSensorReading{20000, 20000, 18500, 21009}));
    EXPECT_CALL(mPosSensor, getPosition()).WillOnce(Return(5.25f));

    device.startPrime();
    runOneMotorStep(device);
    runOneMotorStep(device);

    ASSERT_TRUE(waitForIdle(device));
    EXPECT_EQ(mTimer.state.startCount, 2U);

    const auto pos = device.getMotorPosition();
    ASSERT_TRUE(pos.has_value());
    EXPECT_NEAR(pos.value(), 5.25f, 0.01f);
}

TEST_F(InsuBoxDevicePrimeTest, StallCounterResetsAfterNormalStep)
{
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(0.0f), 0);

    // Baseline -> low delta (8) -> normal delta (40, resets stallCount) -> low delta (8, stallCount=1)
    EXPECT_CALL(mPosSensor, readRawValues())
        .WillOnce(Return(PosSensorReading{20000, 20000, 18500, 21000}))
        .WillOnce(Return(PosSensorReading{20000, 20000, 18500, 21008}))
        .WillOnce(Return(PosSensorReading{20000, 20000, 18500, 21048}))
        .WillOnce(Return(PosSensorReading{20000, 20000, 18500, 21056}));
    EXPECT_CALL(mPosSensor, getPosition()).WillOnce(Return(3.50f));

    device.startPrime();
    runOneMotorStep(device);
    runOneMotorStep(device);
    runOneMotorStep(device);
    // Step 4 must still start because stallCount was reset to 0 after step 2
    runOneMotorStep(device);

    k_sleep(K_MSEC(10));
    device.stop();
    ASSERT_TRUE(waitForIdle(device));
    EXPECT_EQ(mTimer.state.startCount, 4U);
}

TEST_F(InsuBoxDevicePrimeTest, EnforcesUpperPositionBoundBelowReservoirVolume)
{
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    const float startPos = static_cast<float>(CONFIG_IB_PUMP_RESERVOIR_VOLUME) - 3.0f;
    ASSERT_EQ(device.setMotorPosition(startPos), 0);

    uint16_t z2 = 20000;
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly([&]() -> std::optional<PosSensorReading> {
        const PosSensorReading r = {20000, 20000, 18500, z2};
        z2 = static_cast<uint16_t>(z2 + 50);
        return r;
    });
    EXPECT_CALL(mPosSensor, getPosition()).WillOnce(Return(startPos + 2.0f));

    device.startPrime();
    // 297 -> 298 -> 299 (2 steps), then 299 + 1.0 >= 300 aborts cleanly
    runOneMotorStep(device);
    runOneMotorStep(device);

    ASSERT_TRUE(waitForIdle(device));
    EXPECT_EQ(mTimer.state.startCount, 2U);

    const auto pos = device.getMotorPosition();
    ASSERT_TRUE(pos.has_value());
    EXPECT_LT(pos.value(), static_cast<float>(CONFIG_IB_PUMP_RESERVOIR_VOLUME));
}

TEST_F(InsuBoxDevicePrimeTest, RejectsPrimeAtUpperBoundImmediately)
{
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(static_cast<float>(CONFIG_IB_PUMP_RESERVOIR_VOLUME) - 1.0f), 0);

    device.startPrime();
    ASSERT_TRUE(waitForIdle(device, 500));
    EXPECT_EQ(mTimer.state.startCount, 0U);
}

TEST_F(InsuBoxDevicePrimeTest, RejectsUncalibratedSensor)
{
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(0.0f), 0);
    EXPECT_CALL(mPosSensor, isCalibrated()).WillOnce(Return(false));

    device.startPrime();
    ASSERT_TRUE(waitForIdle(device, 500));
    EXPECT_EQ(mTimer.state.startCount, 0U);
}

TEST_F(InsuBoxDevicePrimeTest, RejectsUnknownMotorPosition)
{
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    device.clearMotorPosition();

    device.startPrime();
    ASSERT_TRUE(waitForIdle(device, 500));
    EXPECT_EQ(mTimer.state.startCount, 0U);
}

TEST_F(InsuBoxDevicePrimeTest, AbortsOnSensorReadFailure)
{
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(0.0f), 0);
    EXPECT_CALL(mPosSensor, readRawValues()).WillOnce(Return(std::nullopt));

    device.startPrime();
    ASSERT_TRUE(waitForIdle(device, 500));
    EXPECT_EQ(mTimer.state.startCount, 0U);
}

TEST_F(InsuBoxDevicePrimeTest, AbortsImmediatelyOnMotorFault)
{
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(0.0f), 0);
    EXPECT_CALL(mPosSensor, readRawValues()).WillOnce(Return(PosSensorReading{20000, 20000, 18500, 21000}));
    EXPECT_CALL(mPosSensor, getPosition()).Times(0);

    device.startPrime();
    ASSERT_EQ(mTimer.waitForStart(500), 0);
    device.triggerFault();

    ASSERT_TRUE(waitForIdle(device, 500));
    EXPECT_EQ(mTimer.state.startCount, 1U);
}

TEST_F(InsuBoxDevicePrimeTest, UsesExpectedPrimeSpeedAndPower)
{
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(0.0f), 0);

    uint16_t z2 = 20000;
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly([&]() -> std::optional<PosSensorReading> {
        const PosSensorReading r = {20000, 20000, 18500, z2};
        z2 = static_cast<uint16_t>(z2 + 100);
        return r;
    });
    EXPECT_CALL(mPosSensor, getPosition()).WillOnce(Return(1.0f));

    device.startPrime();
    runOneMotorStep(device);

    ASSERT_FALSE(mDriver.state.pwmPulseHistoryNs.empty());
    EXPECT_EQ(mDriver.state.pwmPulseHistoryNs.front(), EXPECTED_PRIME_VREF_PULSE_NS);
    ASSERT_FALSE(mTimer.state.intervalHistoryNs.empty());
    EXPECT_EQ(mTimer.state.intervalHistoryNs.back(), EXPECTED_PRIME_TARGET_INTERVAL_NS);

    k_sleep(K_MSEC(10));
    device.stop();
    ASSERT_TRUE(waitForIdle(device));
}

TEST_F(InsuBoxDevicePrimeTest, StopRequestStillHaltsActiveRetract)
{
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(50.0f), 0);
    EXPECT_CALL(mPosSensor, getPosition()).WillOnce(Return(50.0f));

    device.startRetract();
    ASSERT_EQ(mTimer.waitForStart(500), 0);
    ASSERT_STREQ(device.getStateName(), "RETRACTING");

    device.stop();
    EXPECT_FALSE(mTimer.state.running);
    ASSERT_TRUE(waitForIdle(device, 500));
}
