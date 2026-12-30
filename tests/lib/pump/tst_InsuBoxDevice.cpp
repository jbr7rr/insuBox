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

    constexpr PosSensorReading r2(uint16_t x1, uint16_t z1, uint16_t x2, uint16_t z2)
    {
        return PosSensorReading::fromTwoSensors(x1, z1, x2, z2);
    }

    class TestableInsuBoxDevice : public InsuBoxDevice
    {
    public:
        TestableInsuBoxDevice(IPumpDeviceCallback &cb, IStepperDriver &driver, IStepTimer &timer, IPosSensor &sensor)
            : InsuBoxDevice(cb, driver, timer, sensor, k_sys_work_q)
        {
        }

        void initDevice()
        {
            init();
        }

        void startBolus(float amount, time_t timestamp = 1000, uint32_t deliveryId = 1U)
        {
            onBolusRequest(amount, timestamp, deliveryId);
        }

        void cancel(uint32_t deliveryId)
        {
            onCancelDelivery(deliveryId);
        }

        void startPrime()
        {
            onPrimeRequest();
        }

        void startRetract()
        {
            onRetractRequest();
        }

        void startCalibration()
        {
            onCalibrateRequest();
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

        MagneticCheckResult checkMagnetic()
        {
            return checkMagneticField();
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
            settings_delete("ibp/epRem");
            mEventLog.clear();
            mDriver.reset();
            mTimer.reset();
            ON_CALL(mPosSensor, isCalibrated()).WillByDefault(Return(true));
            ON_CALL(mPosSensor, beginCalibration()).WillByDefault(Return(true));
            ON_CALL(mPosSensor, estimatePosition()).WillByDefault([this]() {
                return mPosSensor.IPosSensor::estimatePosition();
            });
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

        /// Home from 2 U: 2 seek steps + 1 backoff step, with a constant (stalled) Hall reading.
        void retractToBottom(TestableInsuBoxDevice &device)
        {
            ASSERT_EQ(device.setMotorPosition(2.0f), 0);
            device.startRetract();
            runOneMotorStep(device); // seek 1
            runOneMotorStep(device); // seek 2
            runOneMotorStep(device); // backoff to 0 U
            ASSERT_TRUE(waitForIdle(device, 1500));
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
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(0.0f), 0);

    uint16_t z2 = 20000;
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly([&]() -> std::optional<PosSensorReading> {
        const PosSensorReading r = r2(20000, 20000, 18500, z2);
        z2 = static_cast<uint16_t>(z2 + 100);
        return r;
    });
    EXPECT_CALL(mPosSensor, getPosition()).WillOnce(Return(2.35f));

    // Act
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

    // Assert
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
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(0.0f), 0);

    uint16_t z2 = 20000;
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly([&]() -> std::optional<PosSensorReading> {
        const PosSensorReading r = r2(20000, 20000, 18500, z2);
        z2 = static_cast<uint16_t>(z2 + 120);
        return r;
    });
    EXPECT_CALL(mPosSensor, getPosition()).WillOnce(Return(1.15f));

    // Act
    device.startPrime();
    runOneMotorStep(device);

    // Wait briefly so completionTask finishes, while still inside the 50 ms inter-step delay
    k_sleep(K_MSEC(10));
    ASSERT_FALSE(mTimer.state.running);
    ASSERT_STREQ(device.getStateName(), "PRIMING");

    device.stop();

    // Assert
    ASSERT_TRUE(waitForIdle(device));

    EXPECT_EQ(mTimer.state.startCount, 1U);
    const auto pos = device.getMotorPosition();
    ASSERT_TRUE(pos.has_value());
    EXPECT_NEAR(pos.value(), 1.15f, 0.01f);
}

TEST_F(InsuBoxDevicePrimeTest, AdvancesPastClampedZeroWithoutFalseStall)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(0.0f), 0);

    // Simulate filled reservoir pushed ~7 U below 0 U: getPosition() stays 0.0f during travel,
    // while raw readings shift by 8.0 G (80 scaled units) per 1.0 U step.
    uint16_t z2 = 20500;
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly([&]() -> std::optional<PosSensorReading> {
        const PosSensorReading r = r2(20000, 20000, 18500, z2);
        z2 = static_cast<uint16_t>(z2 + 80);
        return r;
    });
    EXPECT_CALL(mPosSensor, getPosition()).WillOnce(Return(1.40f));

    // Act
    device.startPrime();
    for (int step = 0; step < 8; ++step)
    {
        runOneMotorStep(device);
    }

    k_sleep(K_MSEC(10));

    // Assert
    EXPECT_STREQ(device.getStateName(), "PRIMING");

    // Act
    device.stop();

    // Assert
    ASSERT_TRUE(waitForIdle(device));

    EXPECT_EQ(mTimer.state.startCount, 8U);
    const auto pos = device.getMotorPosition();
    ASSERT_TRUE(pos.has_value());
    EXPECT_NEAR(pos.value(), 1.40f, 0.01f);
}

TEST_F(InsuBoxDevicePrimeTest, SkipsMotorSyncWhenStoppedAtClampedZero)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(0.0f), 0);

    uint16_t z2 = 20500;
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly([&]() -> std::optional<PosSensorReading> {
        const PosSensorReading r = r2(20000, 20000, 18500, z2);
        z2 = static_cast<uint16_t>(z2 + 80);
        return r;
    });
    EXPECT_CALL(mPosSensor, getPosition()).WillOnce(Return(0.0f));

    // Act
    device.startPrime();
    runOneMotorStep(device);
    runOneMotorStep(device);

    k_sleep(K_MSEC(10));
    device.stop();

    // Assert
    ASSERT_TRUE(waitForIdle(device));

    const auto pos = device.getMotorPosition();
    ASSERT_TRUE(pos.has_value());
    EXPECT_NEAR(pos.value(), 2.0f, 0.02f);
}

TEST_F(InsuBoxDevicePrimeTest, StallGuardStopsAfterTwoConsecutiveLowDeltas)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(5.0f), 0);

    // Baseline reading, then 2 consecutive stalled readings (delta = 5.0 and 4.0 < 12.0)
    EXPECT_CALL(mPosSensor, readRawValues())
        .WillOnce(Return(r2(20000, 20000, 18500, 21000)))
        .WillOnce(Return(r2(20000, 20000, 18500, 21005)))
        .WillOnce(Return(r2(20000, 20000, 18500, 21009)));
    EXPECT_CALL(mPosSensor, getPosition()).WillOnce(Return(5.25f));

    // Act
    device.startPrime();
    runOneMotorStep(device);
    runOneMotorStep(device);

    // Assert
    ASSERT_TRUE(waitForIdle(device));
    EXPECT_EQ(mTimer.state.startCount, 2U);

    const auto pos = device.getMotorPosition();
    ASSERT_TRUE(pos.has_value());
    EXPECT_NEAR(pos.value(), 5.25f, 0.01f);
}

TEST_F(InsuBoxDevicePrimeTest, StallCounterResetsAfterNormalStep)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(0.0f), 0);

    // Baseline -> low delta (8) -> normal delta (40, resets stallCount) -> low delta (8, stallCount=1)
    EXPECT_CALL(mPosSensor, readRawValues())
        .WillOnce(Return(r2(20000, 20000, 18500, 21000)))
        .WillOnce(Return(r2(20000, 20000, 18500, 21008)))
        .WillOnce(Return(r2(20000, 20000, 18500, 21048)))
        .WillOnce(Return(r2(20000, 20000, 18500, 21056)));
    EXPECT_CALL(mPosSensor, getPosition()).WillOnce(Return(3.50f));

    // Act
    device.startPrime();
    runOneMotorStep(device);
    runOneMotorStep(device);
    runOneMotorStep(device);
    // Step 4 must still start because stallCount was reset to 0 after step 2
    runOneMotorStep(device);

    k_sleep(K_MSEC(10));
    device.stop();

    // Assert
    ASSERT_TRUE(waitForIdle(device));
    EXPECT_EQ(mTimer.state.startCount, 4U);
}

TEST_F(InsuBoxDevicePrimeTest, EnforcesUpperPositionBoundBelowReservoirVolume)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    const float startPos = static_cast<float>(CONFIG_IB_PUMP_RESERVOIR_VOLUME) - 3.0f;
    ASSERT_EQ(device.setMotorPosition(startPos), 0);

    uint16_t z2 = 20000;
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly([&]() -> std::optional<PosSensorReading> {
        const PosSensorReading r = r2(20000, 20000, 18500, z2);
        z2 = static_cast<uint16_t>(z2 + 50);
        return r;
    });
    EXPECT_CALL(mPosSensor, getPosition()).WillOnce(Return(startPos + 2.0f));

    // Act
    device.startPrime();
    // 297 -> 298 -> 299 (2 steps), then 299 + 1.0 >= 300 aborts cleanly
    runOneMotorStep(device);
    runOneMotorStep(device);

    // Assert
    ASSERT_TRUE(waitForIdle(device));
    EXPECT_EQ(mTimer.state.startCount, 2U);

    const auto pos = device.getMotorPosition();
    ASSERT_TRUE(pos.has_value());
    EXPECT_LT(pos.value(), static_cast<float>(CONFIG_IB_PUMP_RESERVOIR_VOLUME));
}

TEST_F(InsuBoxDevicePrimeTest, RejectsPrimeAtUpperBoundImmediately)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(static_cast<float>(CONFIG_IB_PUMP_RESERVOIR_VOLUME) - 1.0f), 0);

    // Act
    device.startPrime();

    // Assert
    ASSERT_TRUE(waitForIdle(device, 500));
    EXPECT_EQ(mTimer.state.startCount, 0U);
}

TEST_F(InsuBoxDevicePrimeTest, RejectsUncalibratedSensor)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(0.0f), 0);
    EXPECT_CALL(mPosSensor, isCalibrated()).WillRepeatedly(Return(false));

    // Act
    device.startPrime();

    // Assert
    ASSERT_TRUE(waitForIdle(device, 500));
    EXPECT_EQ(mTimer.state.startCount, 0U);
}

TEST_F(InsuBoxDevicePrimeTest, RejectsUnknownMotorPosition)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    device.clearMotorPosition();

    // Act
    device.startPrime();

    // Assert
    ASSERT_TRUE(waitForIdle(device, 500));
    EXPECT_EQ(mTimer.state.startCount, 0U);
}

TEST_F(InsuBoxDevicePrimeTest, AbortsOnSensorReadFailure)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(0.0f), 0);
    EXPECT_CALL(mPosSensor, readRawValues()).WillOnce(Return(std::nullopt));

    // Act
    device.startPrime();

    // Assert
    ASSERT_TRUE(waitForIdle(device, 500));
    EXPECT_EQ(mTimer.state.startCount, 0U);
}

TEST_F(InsuBoxDevicePrimeTest, AbortsImmediatelyOnMotorFault)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(0.0f), 0);
    EXPECT_CALL(mPosSensor, readRawValues()).WillOnce(Return(r2(20000, 20000, 18500, 21000)));
    EXPECT_CALL(mPosSensor, getPosition()).Times(0);

    // Act
    device.startPrime();
    ASSERT_EQ(mTimer.waitForStart(500), 0);
    device.triggerFault();

    // Assert
    ASSERT_TRUE(waitForIdle(device, 500));
    EXPECT_EQ(mTimer.state.startCount, 1U);
}

TEST_F(InsuBoxDevicePrimeTest, UsesExpectedPrimeSpeedAndPower)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(0.0f), 0);

    uint16_t z2 = 20000;
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly([&]() -> std::optional<PosSensorReading> {
        const PosSensorReading r = r2(20000, 20000, 18500, z2);
        z2 = static_cast<uint16_t>(z2 + 100);
        return r;
    });
    EXPECT_CALL(mPosSensor, getPosition()).WillOnce(Return(1.0f));

    // Act
    device.startPrime();
    runOneMotorStep(device);

    // Assert
    ASSERT_FALSE(mDriver.state.pwmPulseHistoryNs.empty());
    EXPECT_EQ(mDriver.state.pwmPulseHistoryNs.front(), EXPECTED_PRIME_VREF_PULSE_NS);
    ASSERT_FALSE(mTimer.state.intervalHistoryNs.empty());
    EXPECT_EQ(mTimer.state.intervalHistoryNs.back(), EXPECTED_PRIME_TARGET_INTERVAL_NS);

    // Act
    k_sleep(K_MSEC(10));
    device.stop();

    // Assert
    ASSERT_TRUE(waitForIdle(device));
}

TEST_F(InsuBoxDevicePrimeTest, StopRequestStillHaltsActiveRetract)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(50.0f), 0);
    EXPECT_CALL(mPosSensor, getPosition()).WillOnce(Return(50.0f));

    // Act
    device.startRetract();
    ASSERT_EQ(mTimer.waitForStart(500), 0);
    ASSERT_STREQ(device.getStateName(), "RETRACTING");

    device.stop();

    // Assert
    EXPECT_FALSE(mTimer.state.running);
    ASSERT_TRUE(waitForIdle(device, 500));
}

TEST_F(InsuBoxDevicePrimeTest, StopBetweenHomingStepsEndsRetractWithoutAnotherStep)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(2.0f), 0);
    EXPECT_CALL(mPosSensor, getPosition()).WillRepeatedly(Return(2.0f));
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly(Return(r2(20000, 20000, 18500, 21000)));
    PumpStatus lastStatus{};
    EXPECT_CALL(mCallback, pumpStatusUpdate(_)).WillRepeatedly([&](const PumpStatus &st) { lastStatus = st; });

    // Act — seek step 1 completes, Stop arrives in the 50 ms gap before seek step 2
    device.startRetract();
    runOneMotorStep(device);
    const uint32_t startsAtStop = mTimer.state.startCount;
    device.stop();

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1000));
    k_sleep(K_MSEC(300));
    EXPECT_EQ(mTimer.state.startCount, startsAtStop);
    EXPECT_EQ(lastStatus.retractCompleted, std::optional<bool>(false));
    EXPECT_EQ(lastStatus.retracted, std::optional<bool>(false));
    EXPECT_FALSE(device.getMotorPosition().has_value()); // homing re-references the position, so it is unknown now
}

TEST_F(InsuBoxDevicePrimeTest, StopDuringFastRetractKeepsKnownPositionAndDoesNotHome)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(12.0f), 0);
    EXPECT_CALL(mPosSensor, getPosition()).WillRepeatedly(Return(12.0f));
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly(Return(r2(20000, 20000, 18500, 21000)));

    // Act — Stop arrives while the fast retract toward 10 U runs, before homing starts
    device.startRetract();
    runOneMotorStep(device);
    const uint32_t startsAtStop = mTimer.state.startCount;
    device.stop();

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1000));
    k_sleep(K_MSEC(300));
    EXPECT_EQ(mTimer.state.startCount, startsAtStop);
    ASSERT_TRUE(device.getMotorPosition().has_value());
    EXPECT_GE(*device.getMotorPosition(), 10.0f);
    EXPECT_LT(*device.getMotorPosition(), 12.0f);
}

TEST_F(InsuBoxDevicePrimeTest, StopDuringClosingRetractStillReportsTheCalibrationResult)
{
    // Arrange — flat readings stall the sweep at 8 U, then the closing retract starts
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    EXPECT_CALL(mPosSensor, isCalibrated()).WillRepeatedly(Return(false));
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly(Return(r2(20000, 20000, 18500, 21000)));
    EXPECT_CALL(mPosSensor, storePositionToLUT(_, _)).WillRepeatedly(Return(true));
    EXPECT_CALL(mPosSensor, clearLUT()).WillOnce(Return(true));
    retractToBottom(device);
    EXPECT_CALL(mCallback, calibrationFinished(CalibrationResult::STALLED)).Times(1);
    PumpStatus lastStatus{};
    EXPECT_CALL(mCallback, pumpStatusUpdate(_)).WillRepeatedly([&](const PumpStatus &st) { lastStatus = st; });

    // Act
    device.startCalibration();
    for (int step = 0; step < 8; ++step)
    {
        runOneMotorStep(device); // 0 -> 8 U
    }
    runOneMotorStep(device); // closing retract: seek 1
    const uint32_t startsAtStop = mTimer.state.startCount;
    device.stop();

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1500));
    k_sleep(K_MSEC(300));
    EXPECT_EQ(mTimer.state.startCount, startsAtStop);
    EXPECT_EQ(lastStatus.retracted, std::optional<bool>(false));
}

TEST_F(InsuBoxDevicePrimeTest, BolusDeliversInChunksAndReportsProgress)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(10.0f), 0);

    ON_CALL(mPosSensor, getPosition()).WillByDefault([&]() { return device.getMotorPosition(); });

    std::vector<BolusProgressUpdate> updates;
    EXPECT_CALL(mCallback, bolusProgressUpdate(_)).WillRepeatedly([&](const BolusProgressUpdate &u) {
        updates.push_back(u);
    });

    // Act
    device.startBolus(0.50f, 12345);
    runOneMotorStep(device);
    runOneMotorStep(device);

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1000));
    ASSERT_GE(updates.size(), 3U);
    EXPECT_TRUE(updates.back().completed);
    EXPECT_NEAR(updates.back().requestedAmount, 0.50f, 0.01f);
    EXPECT_NEAR(updates.back().deliveredAmount, 0.50f, 0.03f);
    EXPECT_EQ(updates.back().requestedTimestamp, 12345);
}

TEST_F(InsuBoxDevicePrimeTest, SmallestAllowedBolusMovesTheMotor)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(10.0f), 0);
    ON_CALL(mPosSensor, getPosition()).WillByDefault([&]() { return device.getMotorPosition(); });
    BolusProgressUpdate last{};
    EXPECT_CALL(mCallback, bolusProgressUpdate(_)).WillRepeatedly([&](const BolusProgressUpdate &u) { last = u; });

    // Act
    device.startBolus(SafetyLimits::MIN_BOLUS_UNITS, 12345);
    runOneMotorStep(device);

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1000));
    EXPECT_TRUE(last.completed);
    EXPECT_NEAR(last.deliveredAmount, SafetyLimits::MIN_BOLUS_UNITS, 0.01f);
}

TEST_F(InsuBoxDevicePrimeTest, BolusWhenUncalibrated_ReportsCompletedZeroDelivery)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    EXPECT_CALL(mPosSensor, isCalibrated()).WillRepeatedly(Return(false));

    BolusProgressUpdate lastUpdate = {};
    EXPECT_CALL(mCallback, bolusProgressUpdate(_)).WillOnce([&](const BolusProgressUpdate &u) { lastUpdate = u; });

    // Act
    device.startBolus(2.0f, 999);

    // Assert — reports completed=true with 0 delivered so PumpService is never stuck in DELIVERING_BOLUS
    EXPECT_TRUE(lastUpdate.completed);
    EXPECT_FLOAT_EQ(lastUpdate.requestedAmount, 2.0f);
    EXPECT_FLOAT_EQ(lastUpdate.deliveredAmount, 0.0f);
}

TEST_F(InsuBoxDevicePrimeTest, BolusRespectsMotorTravelLimitWhenSensorLagsBehind)
{
    // Arrange — motor is at 299.90 U while Hall sensor lags 0.50 U behind (within 1.5 U tolerance)
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    const float startMotorPos = static_cast<float>(CONFIG_IB_PUMP_RESERVOIR_VOLUME) - 0.10f;
    ASSERT_EQ(device.setMotorPosition(startMotorPos), 0);
    const float alignedStartPos = device.getMotorPosition().value();
    ON_CALL(mPosSensor, getPosition()).WillByDefault([&]() { return device.getMotorPosition().value() - 0.50f; });

    BolusProgressUpdate lastUpdate = {};
    EXPECT_CALL(mCallback, bolusProgressUpdate(_)).WillRepeatedly([&](const BolusProgressUpdate &u) {
        lastUpdate = u;
    });

    // Act — request 0.25 U (which sensor-based reservoir would allow)
    device.startBolus(0.25f, 999);
    runOneMotorStep(device);

    // Assert — motor never exceeds reservoir volume and preserves original requestedAmount
    ASSERT_TRUE(waitForIdle(device, 1000));
    ASSERT_TRUE(device.getMotorPosition().has_value());
    EXPECT_LE(device.getMotorPosition().value(), static_cast<float>(CONFIG_IB_PUMP_RESERVOIR_VOLUME) + 1e-4f);
    EXPECT_TRUE(lastUpdate.completed);
    EXPECT_FLOAT_EQ(lastUpdate.requestedAmount, 0.25f);
    EXPECT_LE(lastUpdate.deliveredAmount,
              (static_cast<float>(CONFIG_IB_PUMP_RESERVOIR_VOLUME) - alignedStartPos) + 1e-4f);
}

TEST_F(InsuBoxDevicePrimeTest, BolusAbortsOnMotorSensorPositionMismatch)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(10.0f), 0);

    // Sensor disagrees by 5.0 U (> 1.5 U tolerance)
    EXPECT_CALL(mPosSensor, getPosition()).WillOnce(Return(15.0f));

    BolusProgressUpdate lastUpdate = {};
    EXPECT_CALL(mCallback, bolusProgressUpdate(_)).WillOnce([&](const BolusProgressUpdate &u) { lastUpdate = u; });
    EXPECT_CALL(mCallback, hardwareFaultDetected(AnnunciationType::MECHANICAL_ISSUE)).Times(1);

    // Act
    device.startBolus(1.0f);

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1000));
    EXPECT_EQ(mTimer.state.startCount, 0U);
    EXPECT_TRUE(lastUpdate.completed);
    EXPECT_FLOAT_EQ(lastUpdate.deliveredAmount, 0.0f);
}

TEST_F(InsuBoxDevicePrimeTest, BolusCanBeCancelledMidDelivery)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(10.0f), 0);
    ON_CALL(mPosSensor, getPosition()).WillByDefault([&]() { return device.getMotorPosition(); });

    BolusProgressUpdate lastUpdate = {};
    EXPECT_CALL(mCallback, bolusProgressUpdate(_)).WillRepeatedly([&](const BolusProgressUpdate &u) {
        lastUpdate = u;
    });

    // Act
    device.startBolus(2.0f);
    ASSERT_EQ(mTimer.waitForStart(500), 0);
    for (uint32_t i = 0; i < 10U && mTimer.state.running; ++i)
    {
        device.tickStep();
    }
    device.stop();

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1000));
    EXPECT_TRUE(lastUpdate.completed);
    EXPECT_LT(lastUpdate.deliveredAmount, 1.0f);
}

TEST_F(InsuBoxDevicePrimeTest, cancel_Should_OnlyStopTheDeliveryWithThatId)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(10.0f), 0);
    ON_CALL(mPosSensor, getPosition()).WillByDefault([&]() { return device.getMotorPosition(); });
    BolusProgressUpdate lastUpdate = {};
    EXPECT_CALL(mCallback, bolusProgressUpdate(_)).WillRepeatedly([&](const BolusProgressUpdate &u) {
        lastUpdate = u;
    });
    device.startBolus(2.0f, 1000, 8U);
    ASSERT_EQ(mTimer.waitForStart(500), 0);

    // Act: a late cancel of the delivery before this one
    device.cancel(7U);

    // Assert
    EXPECT_TRUE(mTimer.state.running);
    EXPECT_FALSE(lastUpdate.completed);

    // Act
    device.cancel(8U);

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1000));
    EXPECT_TRUE(lastUpdate.completed);
    EXPECT_LT(lastUpdate.deliveredAmount, 1.0f);
}

TEST_F(InsuBoxDevicePrimeTest, BolusAbortsOnMotorFault)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(10.0f), 0);
    ON_CALL(mPosSensor, getPosition()).WillByDefault([&]() { return device.getMotorPosition(); });

    BolusProgressUpdate lastUpdate = {};
    EXPECT_CALL(mCallback, bolusProgressUpdate(_)).WillRepeatedly([&](const BolusProgressUpdate &u) {
        lastUpdate = u;
    });

    // Act
    device.startBolus(1.0f);
    ASSERT_EQ(mTimer.waitForStart(500), 0);
    device.triggerFault();

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1000));
    EXPECT_TRUE(lastUpdate.completed);
    EXPECT_FLOAT_EQ(lastUpdate.deliveredAmount, 0.0f);
}

TEST_F(InsuBoxDevicePrimeTest, RejectsConcurrentRequestsWhenBusyAndIgnoresStopWhenIdle)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(10.0f), 0);
    ON_CALL(mPosSensor, getPosition()).WillByDefault([&]() { return device.getMotorPosition(); });

    // Act - stop when idle is a no-op
    device.stop();

    // Assert
    EXPECT_STREQ(device.getStateName(), "IDLE");

    // Act
    device.startBolus(1.0f);
    ASSERT_EQ(mTimer.waitForStart(500), 0);

    // Assert
    EXPECT_STREQ(device.getStateName(), "DELIVERING_BOLUS");

    // Act - busy requests must be rejected without changing state
    device.startBolus(1.0f);
    device.startRetract();
    device.startPrime();

    // Assert
    EXPECT_STREQ(device.getStateName(), "DELIVERING_BOLUS");

    // Act
    device.stop();

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1000));
}

TEST_F(InsuBoxDevicePrimeTest, EndPlayCompensationValidationAndTakeUpAfterRetract)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);

    // Act
    const bool negOk = device.setEndPlayCompensationUnits(-0.1f);
    const bool overOk = device.setEndPlayCompensationUnits(0.6f);
    const bool zeroStepsOk = device.setEndPlayCompensationUnits(0.001f); // quantizes to 0 steps
    const bool nanOk = device.setEndPlayCompensationUnits(NAN);
    const bool validOk = device.setEndPlayCompensationUnits(0.20f);

    // Assert
    EXPECT_FALSE(negOk);
    EXPECT_FALSE(overOk);
    EXPECT_FALSE(zeroStepsOk);
    EXPECT_FALSE(nanOk);
    ASSERT_TRUE(validOk);
    EXPECT_FLOAT_EQ(device.getEndPlayCompensationUnits(), 0.20f);

    // Arrange - complete a retract (fast retract -> seek stop -> backoff -> IDLE) to arm end-play take-up
    ASSERT_EQ(device.setMotorPosition(15.0f), 0);
    EXPECT_CALL(mPosSensor, getPosition())
        .WillOnce(Return(15.0f)) // startRetract sync
        .WillOnce(Return(0.0f))  // finishRetract check
        .WillRepeatedly([&]() { return device.getMotorPosition(); });
    EXPECT_CALL(mPosSensor, readRawValues())
        .WillOnce(Return(r2(20000, 20000, 18500, 21000)))
        .WillOnce(Return(r2(20000, 20000, 18500, 21005)))
        .WillOnce(Return(r2(20000, 20000, 18500, 21008)));

    device.startRetract();
    runOneMotorStep(device); // fast retract 15 -> 10
    runOneMotorStep(device); // seek step 1
    runOneMotorStep(device); // seek step 2
    runOneMotorStep(device); // backoff -0.25 -> 0
    ASSERT_TRUE(waitForIdle(device, 1500));

    const uint32_t startsBeforeBolus = mTimer.state.startCount;

    BolusProgressUpdate lastUpdate = {};
    EXPECT_CALL(mCallback, bolusProgressUpdate(_)).WillRepeatedly([&](const BolusProgressUpdate &u) {
        lastUpdate = u;
    });

    // Act - first bolus after retract: 1 extra take-up move + 1 delivery move (0.25 U)
    device.startBolus(0.25f);
    runOneMotorStep(device); // end-play take-up (0.20 U, not counted as delivered)
    runOneMotorStep(device); // actual bolus (0.25 U)

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1000));
    EXPECT_EQ(mTimer.state.startCount - startsBeforeBolus, 2U);
    EXPECT_TRUE(lastUpdate.completed);
    EXPECT_NEAR(lastUpdate.deliveredAmount, 0.25f, 0.03f);

    // Arrange - second consecutive bolus: no repeat take-up (only 1 delivery move)
    const uint32_t startsBeforeSecond = mTimer.state.startCount;

    // Act
    device.startBolus(0.25f);
    runOneMotorStep(device);

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1000));
    EXPECT_EQ(mTimer.state.startCount - startsBeforeSecond, 1U);
}

TEST_F(InsuBoxDevicePrimeTest, RetractRetriesAndAbortsWhenSensorStillNotRetracted)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(2.0f), 0);

    // Sensor reports 5.0 U every time (> 1.5 U tolerance), forcing 2 retries then abort
    EXPECT_CALL(mPosSensor, getPosition()).WillRepeatedly(Return(5.0f));
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly(Return(r2(20000, 20000, 18500, 21000)));

    // Act
    device.startRetract();
    // 3 attempts x (2 seek steps + 1 backoff step) = 9 motor moves
    for (int i = 0; i < 9; ++i)
    {
        runOneMotorStep(device);
    }

    // Assert
    ASSERT_TRUE(waitForIdle(device, 2000));
    EXPECT_FALSE(device.getMotorPosition().has_value());
}

TEST_F(InsuBoxDevicePrimeTest, RetractAbortsOnSensorReadFailureDuringHoming)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(2.0f), 0);
    EXPECT_CALL(mPosSensor, getPosition()).WillOnce(Return(2.0f));
    EXPECT_CALL(mPosSensor, readRawValues()).WillOnce(Return(std::nullopt));

    // Act
    device.startRetract();

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1000));
    EXPECT_FALSE(device.getMotorPosition().has_value());
}

TEST_F(InsuBoxDevicePrimeTest, UncalibratedRetractStopsAtBottomWithoutCalibrating)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    EXPECT_CALL(mPosSensor, isCalibrated()).WillRepeatedly(Return(false));
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly(Return(r2(20000, 20000, 18500, 21000)));
    EXPECT_CALL(mPosSensor, storePositionToLUT(_, _)).Times(0);
    PumpStatus lastStatus{};
    EXPECT_CALL(mCallback, pumpStatusUpdate(_)).WillRepeatedly([&](const PumpStatus &st) { lastStatus = st; });

    // Act
    retractToBottom(device);
    k_sleep(K_MSEC(300));

    // Assert
    EXPECT_EQ(mTimer.state.startCount, 3U);
    EXPECT_EQ(lastStatus.retractCompleted, std::optional<bool>(true));
    EXPECT_EQ(lastStatus.retracted, std::optional<bool>(true));
    EXPECT_EQ(lastStatus.calibrated, std::optional<bool>(false));
    ASSERT_TRUE(device.getMotorPosition().has_value());
    EXPECT_NEAR(*device.getMotorPosition(), 0.0f, 0.01f);
}

TEST_F(InsuBoxDevicePrimeTest, CalibrateIsRefusedWhenPlungerWasNeverRetracted)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(0.0f), 0);
    EXPECT_CALL(mPosSensor, storePositionToLUT(_, _)).Times(0);
    EXPECT_CALL(mPosSensor, clearLUT()).Times(0);
    EXPECT_CALL(mCallback, calibrationFinished(CalibrationResult::NOT_READY)).Times(1);

    // Act
    device.startCalibration();
    k_sleep(K_MSEC(300));

    // Assert
    EXPECT_STREQ(device.getStateName(), "IDLE");
    EXPECT_EQ(mTimer.state.startCount, 0U);
}

TEST_F(InsuBoxDevicePrimeTest, FailedRetractClearsRetractedStateAndBlocksCalibration)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    EXPECT_CALL(mPosSensor, getPosition()).WillRepeatedly(Return(0.5f));
    EXPECT_CALL(mPosSensor, readRawValues())
        .WillOnce(Return(r2(20000, 20000, 18500, 21000)))
        .WillOnce(Return(r2(20000, 20000, 18500, 21000)))
        .WillOnce(Return(r2(20000, 20000, 18500, 21000)))
        .WillOnce(Return(std::nullopt)); // second retract fails at its first homing read
    retractToBottom(device);
    PumpStatus lastStatus{};
    EXPECT_CALL(mCallback, pumpStatusUpdate(_)).WillRepeatedly([&](const PumpStatus &st) { lastStatus = st; });
    EXPECT_CALL(mCallback, calibrationFinished(CalibrationResult::NOT_READY)).Times(1);

    // Act
    device.startRetract();
    ASSERT_TRUE(waitForIdle(device, 1000));
    const uint32_t startsBefore = mTimer.state.startCount;
    device.startCalibration();
    k_sleep(K_MSEC(300));

    // Assert
    EXPECT_EQ(lastStatus.retracted, std::optional<bool>(false));
    EXPECT_EQ(mTimer.state.startCount, startsBefore);
}

TEST_F(InsuBoxDevicePrimeTest, CalibrationSweepPassesThenRetractsAndReportsPassed)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    EXPECT_CALL(mPosSensor, getPosition()).WillRepeatedly(Return(0.5f));
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly(Return(r2(20000, 20000, 18500, 21000)));
    retractToBottom(device);
    const int top = CONFIG_IB_PUMP_RESERVOIR_VOLUME;
    Sequence storeOrder;
    EXPECT_CALL(mPosSensor, storePositionToLUT(top - 1, _)).InSequence(storeOrder).WillOnce(Return(true));
    EXPECT_CALL(mPosSensor, storePositionToLUT(top, _)).InSequence(storeOrder).WillOnce(Return(true));
    PumpStatus lastStatus{};
    EXPECT_CALL(mCallback, pumpStatusUpdate(_)).WillRepeatedly([&](const PumpStatus &st) { lastStatus = st; });
    EXPECT_CALL(mCallback, calibrationFinished(CalibrationResult::PASSED)).Times(1);
    EXPECT_CALL(mPosSensor, clearLUT()).Times(0);
    EXPECT_CALL(mPosSensor, restoreSavedLUT()).Times(0);
    EXPECT_CALL(mCallback, calibrationProgress(_)).Times(AnyNumber());
    EXPECT_CALL(mCallback, calibrationProgress(100U)).Times(1);

    // Act — skip the long sweep: the first sample is taken 100 ms after the request
    device.startCalibration();
    ASSERT_EQ(device.setMotorPosition(static_cast<float>(top - 1)), 0);
    runOneMotorStep(device); // top-1 -> top
    runOneMotorStep(device); // closing retract: seek 1 (sensor sync puts the motor at 0.5 U)
    runOneMotorStep(device); // seek 2
    runOneMotorStep(device); // backoff

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1500));
    EXPECT_EQ(lastStatus.retractCompleted, std::optional<bool>(true));
    EXPECT_EQ(lastStatus.retracted, std::optional<bool>(true));
}

TEST_F(InsuBoxDevicePrimeTest, StopMidStepDuringCalibrationRestoresSavedLutAndDoesNotMoveAgain)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    EXPECT_CALL(mPosSensor, getPosition()).WillRepeatedly(Return(0.5f));
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly(Return(r2(20000, 20000, 18500, 21000)));
    retractToBottom(device);
    EXPECT_CALL(mPosSensor, storePositionToLUT(0, _)).WillOnce(Return(true));
    EXPECT_CALL(mPosSensor, restoreSavedLUT()).WillOnce(Return(LutRestoreResult::RESTORED));
    EXPECT_CALL(mPosSensor, clearLUT()).Times(0);
    EXPECT_CALL(mCallback, calibrationFinished(CalibrationResult::ABORTED)).Times(1);
    PumpStatus lastStatus{};
    EXPECT_CALL(mCallback, pumpStatusUpdate(_)).WillRepeatedly([&](const PumpStatus &st) { lastStatus = st; });

    // Act
    device.startCalibration();
    ASSERT_EQ(mTimer.waitForStart(500), 0);
    for (uint32_t i = 0; i < 20U && mTimer.state.running; ++i)
    {
        device.tickStep();
    }
    ASSERT_TRUE(mTimer.state.running);
    const uint32_t startsAtStop = mTimer.state.startCount;
    device.stop();

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1000));
    k_sleep(K_MSEC(300));
    EXPECT_EQ(mTimer.state.startCount, startsAtStop);
    EXPECT_EQ(lastStatus.retracted, std::optional<bool>(false));
}

TEST_F(InsuBoxDevicePrimeTest, StopBetweenCalibrationStepsAbortsBeforeTheNextStep)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    EXPECT_CALL(mPosSensor, getPosition()).WillRepeatedly(Return(0.5f));
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly(Return(r2(20000, 20000, 18500, 21000)));
    retractToBottom(device);
    EXPECT_CALL(mPosSensor, storePositionToLUT(0, _)).WillOnce(Return(true));
    EXPECT_CALL(mPosSensor, restoreSavedLUT()).WillOnce(Return(LutRestoreResult::RESTORED));
    EXPECT_CALL(mCallback, calibrationFinished(CalibrationResult::ABORTED)).Times(1);

    // Act — step 0 -> 1 completes, Stop arrives in the 100 ms gap before sample 1
    device.startCalibration();
    runOneMotorStep(device);
    const uint32_t startsAtStop = mTimer.state.startCount;
    device.stop();

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1000));
    k_sleep(K_MSEC(300));
    EXPECT_EQ(mTimer.state.startCount, startsAtStop);
}

TEST_F(InsuBoxDevicePrimeTest, CalibrationFlatStallClearsLutAndRetracts)
{
    // Arrange — readings never change, so the flat-stall check trips at 8 U (positions 5..8)
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    EXPECT_CALL(mPosSensor, isCalibrated()).WillRepeatedly(Return(false));
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly(Return(r2(20000, 20000, 18500, 21000)));
    EXPECT_CALL(mPosSensor, storePositionToLUT(_, _)).WillRepeatedly(Return(true));
    retractToBottom(device);
    EXPECT_CALL(mPosSensor, clearLUT()).WillOnce(Return(true));
    EXPECT_CALL(mPosSensor, restoreSavedLUT()).Times(0);
    EXPECT_CALL(mCallback, calibrationFinished(CalibrationResult::STALLED)).Times(1);

    // Act
    device.startCalibration();
    for (int step = 0; step < 8; ++step)
    {
        runOneMotorStep(device); // 0 -> 8 U
    }
    runOneMotorStep(device); // closing retract: seek 1
    runOneMotorStep(device); // seek 2
    runOneMotorStep(device); // backoff

    // Assert
    ASSERT_TRUE(waitForIdle(device, 2500));
    ASSERT_TRUE(device.getMotorPosition().has_value());
    EXPECT_NEAR(*device.getMotorPosition(), 0.0f, 0.01f);
}

TEST_F(InsuBoxDevicePrimeTest, CalibrationSelfTestFailureClearsLutAndRetracts)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    EXPECT_CALL(mPosSensor, getPosition()).WillRepeatedly(Return(0.5f));
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly(Return(r2(20000, 20000, 18500, 21000)));
    retractToBottom(device);
    EXPECT_CALL(mPosSensor, storePositionToLUT(CONFIG_IB_PUMP_RESERVOIR_VOLUME, _)).WillOnce(Return(false));
    EXPECT_CALL(mPosSensor, clearLUT()).WillOnce(Return(true));
    EXPECT_CALL(mCallback, calibrationFinished(CalibrationResult::SELF_TEST_FAILED)).Times(1);

    // Act — the full table is post-processed when the last sample is stored
    device.startCalibration();
    ASSERT_EQ(device.setMotorPosition(static_cast<float>(CONFIG_IB_PUMP_RESERVOIR_VOLUME)), 0);
    runOneMotorStep(device); // closing retract: seek 1
    runOneMotorStep(device); // seek 2
    runOneMotorStep(device); // backoff

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1500));
}

TEST_F(InsuBoxDevicePrimeTest, CalibrationSensorReadFailureClearsLutAndRetracts)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    EXPECT_CALL(mPosSensor, getPosition()).WillRepeatedly(Return(0.5f));
    EXPECT_CALL(mPosSensor, readRawValues())
        .WillOnce(Return(r2(20000, 20000, 18500, 21000)))
        .WillOnce(Return(r2(20000, 20000, 18500, 21000)))
        .WillOnce(Return(r2(20000, 20000, 18500, 21000)))
        .WillOnce(Return(r2(20000, 20000, 18500, 21000))) // calibration sample 0
        .WillOnce(Return(std::nullopt))                   // calibration sample 1 fails
        .WillRepeatedly(Return(r2(20000, 20000, 18500, 21000)));
    retractToBottom(device);
    EXPECT_CALL(mPosSensor, storePositionToLUT(0, _)).WillOnce(Return(true));
    EXPECT_CALL(mPosSensor, clearLUT()).WillOnce(Return(true));
    EXPECT_CALL(mCallback, calibrationFinished(CalibrationResult::SENSOR_ERROR)).Times(1);

    // Act
    device.startCalibration();
    runOneMotorStep(device); // 0 -> 1 U
    runOneMotorStep(device); // closing retract: seek 1
    runOneMotorStep(device); // seek 2
    runOneMotorStep(device); // backoff

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1500));
}

TEST_F(InsuBoxDevicePrimeTest, CalibrationMotorFaultClearsLutWithoutRetracting)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    EXPECT_CALL(mPosSensor, getPosition()).WillRepeatedly(Return(0.5f));
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly(Return(r2(20000, 20000, 18500, 21000)));
    retractToBottom(device);
    EXPECT_CALL(mPosSensor, storePositionToLUT(0, _)).WillOnce(Return(true));
    EXPECT_CALL(mPosSensor, clearLUT()).WillOnce(Return(true));
    EXPECT_CALL(mPosSensor, restoreSavedLUT()).Times(0);
    EXPECT_CALL(mCallback, calibrationFinished(CalibrationResult::MOTOR_FAULT)).Times(1);

    // Act
    device.startCalibration();
    ASSERT_EQ(mTimer.waitForStart(500), 0);
    const uint32_t startsAtFault = mTimer.state.startCount;
    device.triggerFault();

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1000));
    k_sleep(K_MSEC(300));
    EXPECT_EQ(mTimer.state.startCount, startsAtFault);
}

TEST_F(InsuBoxDevicePrimeTest, StopAtTheLastCalibrationSampleKeepsThePassButSkipsTheClosingRetract)
{
    // Arrange — Stop arrives while the 100% progress is reported, before the closing retract starts
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    EXPECT_CALL(mPosSensor, getPosition()).WillRepeatedly(Return(0.5f));
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly(Return(r2(20000, 20000, 18500, 21000)));
    retractToBottom(device);
    const int top = CONFIG_IB_PUMP_RESERVOIR_VOLUME;
    EXPECT_CALL(mPosSensor, storePositionToLUT(_, _)).WillRepeatedly(Return(true));
    EXPECT_CALL(mPosSensor, clearLUT()).Times(0);
    EXPECT_CALL(mPosSensor, restoreSavedLUT()).Times(0);
    EXPECT_CALL(mCallback, calibrationProgress(_)).Times(AnyNumber());
    EXPECT_CALL(mCallback, calibrationProgress(100U)).WillOnce([&](uint8_t) { device.stop(); });
    PumpStatus statusAtResult{};
    PumpStatus lastStatus{};
    EXPECT_CALL(mCallback, pumpStatusUpdate(_)).WillRepeatedly([&](const PumpStatus &st) { lastStatus = st; });
    EXPECT_CALL(mCallback, calibrationFinished(CalibrationResult::PASSED)).WillOnce([&](CalibrationResult) {
        statusAtResult = lastStatus;
    });

    // Act
    device.startCalibration();
    ASSERT_EQ(device.setMotorPosition(static_cast<float>(top - 1)), 0);
    runOneMotorStep(device); // top-1 -> top
    const uint32_t startsAfterSweep = mTimer.state.startCount;

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1500));
    k_sleep(K_MSEC(300));
    EXPECT_EQ(mTimer.state.startCount, startsAfterSweep);
    EXPECT_EQ(statusAtResult.retracted, std::optional<bool>(false));
}

TEST_F(InsuBoxDevicePrimeTest, StopDuringTheBottomStopHallReadDoesNotStartTheBackoff)
{
    // Arrange — the third homing read confirms the stall; Stop arrives while it is read
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(2.0f), 0);
    int reads = 0;
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly([&]() {
        if (++reads == 3)
        {
            device.stop();
        }
        return std::optional<PosSensorReading>(r2(20000, 20000, 18500, 21000));
    });
    PumpStatus lastStatus{};
    EXPECT_CALL(mCallback, pumpStatusUpdate(_)).WillRepeatedly([&](const PumpStatus &st) { lastStatus = st; });

    // Act
    device.startRetract();
    runOneMotorStep(device); // seek 1
    runOneMotorStep(device); // seek 2
    const uint32_t startsBeforeBackoff = mTimer.state.startCount;

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1000));
    k_sleep(K_MSEC(300));
    EXPECT_EQ(reads, 3);
    EXPECT_EQ(mTimer.state.startCount, startsBeforeBackoff);
    EXPECT_FALSE(mTimer.state.running);
    EXPECT_EQ(lastStatus.retractCompleted, std::optional<bool>(false));
    EXPECT_FALSE(device.getMotorPosition().has_value());
}

TEST_F(InsuBoxDevicePrimeTest, ClosingRetractFaultAfterAPassReportsPassedOnlyAfterANotRetractedStatus)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    EXPECT_CALL(mPosSensor, getPosition()).WillRepeatedly(Return(0.5f));
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly(Return(r2(20000, 20000, 18500, 21000)));
    retractToBottom(device);
    const int top = CONFIG_IB_PUMP_RESERVOIR_VOLUME;
    EXPECT_CALL(mPosSensor, storePositionToLUT(_, _)).WillRepeatedly(Return(true));
    EXPECT_CALL(mCallback, calibrationProgress(_)).Times(AnyNumber());
    PumpStatus statusAtResult{};
    PumpStatus lastStatus{};
    EXPECT_CALL(mCallback, pumpStatusUpdate(_)).WillRepeatedly([&](const PumpStatus &st) { lastStatus = st; });
    EXPECT_CALL(mCallback, calibrationFinished(CalibrationResult::PASSED)).WillOnce([&](CalibrationResult) {
        statusAtResult = lastStatus;
    });

    // Act — driver fault during the first closing seek
    device.startCalibration();
    ASSERT_EQ(device.setMotorPosition(static_cast<float>(top - 1)), 0);
    runOneMotorStep(device); // top-1 -> top
    ASSERT_EQ(mTimer.waitForStart(500), 0);
    device.triggerFault();

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1000));
    EXPECT_EQ(statusAtResult.retractCompleted, std::optional<bool>(false));
    EXPECT_EQ(statusAtResult.retracted, std::optional<bool>(false));
}

TEST_F(InsuBoxDevicePrimeTest, FailedLutDeletionReportsStorageFaultAndALaterStopDoesNotRestoreThatLut)
{
    // Arrange — the sweep stalls at 8 U and the saved LUT cannot be deleted
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    EXPECT_CALL(mPosSensor, isCalibrated()).WillRepeatedly(Return(false));
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly(Return(r2(20000, 20000, 18500, 21000)));
    EXPECT_CALL(mPosSensor, storePositionToLUT(_, _)).WillRepeatedly(Return(true));
    retractToBottom(device);
    EXPECT_CALL(mPosSensor, clearLUT()).WillOnce(Return(false)).WillOnce(Return(true));
    EXPECT_CALL(mPosSensor, restoreSavedLUT()).Times(0);
    {
        InSequence results;
        EXPECT_CALL(mCallback, calibrationFinished(CalibrationResult::STORAGE_FAULT)).Times(1);
        EXPECT_CALL(mCallback, calibrationFinished(CalibrationResult::ABORTED)).Times(1);
    }

    // Act 1 — failed sweep, then the closing retract homes the plunger
    device.startCalibration();
    for (int step = 0; step < 8; ++step)
    {
        runOneMotorStep(device); // 0 -> 8 U
    }
    runOneMotorStep(device); // closing retract: seek 1
    runOneMotorStep(device); // seek 2
    runOneMotorStep(device); // backoff
    ASSERT_TRUE(waitForIdle(device, 2500));

    // Act 2 — start again and stop before the first sample
    device.startCalibration();
    ASSERT_STREQ(device.getStateName(), "CAL_SENSOR");
    device.stop();

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1000));
}

TEST_F(InsuBoxDevicePrimeTest, CalibrationIsRefusedWithStorageFaultWhenTheSweepMarkerCannotBeSaved)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    EXPECT_CALL(mPosSensor, getPosition()).WillRepeatedly(Return(0.5f));
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly(Return(r2(20000, 20000, 18500, 21000)));
    retractToBottom(device);
    const uint32_t startsBefore = mTimer.state.startCount;
    EXPECT_CALL(mPosSensor, beginCalibration()).WillOnce(Return(false));
    EXPECT_CALL(mPosSensor, storePositionToLUT(_, _)).Times(0);
    EXPECT_CALL(mPosSensor, clearLUT()).Times(0);
    EXPECT_CALL(mPosSensor, restoreSavedLUT()).Times(0);
    PumpStatus statusAtResult{};
    PumpStatus lastStatus{};
    EXPECT_CALL(mCallback, pumpStatusUpdate(_)).WillRepeatedly([&](const PumpStatus &st) { lastStatus = st; });
    EXPECT_CALL(mCallback, calibrationFinished(CalibrationResult::STORAGE_FAULT)).WillOnce([&](CalibrationResult) {
        statusAtResult = lastStatus;
    });

    // Act
    device.startCalibration();

    // Assert — nothing moved, so the plunger is still known to be retracted
    ASSERT_TRUE(waitForIdle(device, 500));
    k_sleep(K_MSEC(300));
    EXPECT_EQ(mTimer.state.startCount, startsBefore);
    EXPECT_EQ(statusAtResult.retracted, std::optional<bool>(true));
}

TEST_F(InsuBoxDevicePrimeTest, StopThatCannotRestoreBecauseOfStorageReportsStorageFault)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    EXPECT_CALL(mPosSensor, getPosition()).WillRepeatedly(Return(0.5f));
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly(Return(r2(20000, 20000, 18500, 21000)));
    retractToBottom(device);
    EXPECT_CALL(mPosSensor, restoreSavedLUT()).WillOnce(Return(LutRestoreResult::STORAGE_ERROR));
    EXPECT_CALL(mPosSensor, clearLUT()).Times(0);
    EXPECT_CALL(mCallback, calibrationFinished(CalibrationResult::STORAGE_FAULT)).Times(1);

    // Act — stop before the first sample
    device.startCalibration();
    device.stop();

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1000));
}

TEST_F(InsuBoxDevicePrimeTest, PrimeAbortsOnOutOfRangeReadingWithoutSettlingAsStall)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(1.0f), 0);

    // First reading valid, second reading has out-of-range channel -> must abort safely, not treat as stall
    EXPECT_CALL(mPosSensor, readRawValues())
        .WillOnce(Return(r2(20000, 20000, 18500, 21000)))
        .WillOnce(Return(r2(PosSensorMath::SCALED_MAX + 1, 20000, 18500, 21000)));
    EXPECT_CALL(mCallback, hardwareFaultDetected(AnnunciationType::MAGNETIC_FAULT)).Times(1);

    PumpStatus lastStatus{};
    EXPECT_CALL(mCallback, pumpStatusUpdate(_)).WillRepeatedly([&](const PumpStatus &st) { lastStatus = st; });

    // Act
    device.startPrime();
    runOneMotorStep(device);

    // Assert
    ASSERT_TRUE(waitForIdle(device, 2000));
    ASSERT_TRUE(lastStatus.primed.has_value());
    EXPECT_FALSE(*lastStatus.primed);
}

TEST_F(InsuBoxDevicePrimeTest, HomingAbortsOnMotorFaultDuringSeekAndClearsPosition)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(2.0f), 0);
    EXPECT_CALL(mPosSensor, getPosition()).WillOnce(Return(2.0f));
    EXPECT_CALL(mPosSensor, readRawValues()).WillOnce(Return(r2(20000, 20000, 18500, 21000)));

    // Act
    device.startRetract();
    ASSERT_EQ(mTimer.waitForStart(500), 0);
    device.triggerFault();

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1000));
    EXPECT_FALSE(device.getMotorPosition().has_value());
}

TEST_F(InsuBoxDevicePrimeTest, EndPlayTakeUpMotorErrorAbortsBolusCleanly)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_TRUE(device.setEndPlayCompensationUnits(0.20f));
    ASSERT_EQ(device.setMotorPosition(2.0f), 0);

    EXPECT_CALL(mPosSensor, getPosition()).WillOnce(Return(2.0f)).WillOnce(Return(0.0f)).WillRepeatedly([&]() {
        return device.getMotorPosition();
    });
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly(Return(r2(20000, 20000, 18500, 21000)));

    device.startRetract();
    runOneMotorStep(device);
    runOneMotorStep(device);
    runOneMotorStep(device);
    ASSERT_TRUE(waitForIdle(device, 1500));

    // Inject driver failure on end-play take-up
    mDriver.state.setVrefErr = -EIO;
    BolusProgressUpdate lastUpdate = {};
    EXPECT_CALL(mCallback, bolusProgressUpdate(_)).WillOnce([&](const BolusProgressUpdate &u) { lastUpdate = u; });

    // Act
    device.startBolus(0.25f);

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1000));
    EXPECT_TRUE(lastUpdate.completed);
    EXPECT_FLOAT_EQ(lastUpdate.deliveredAmount, 0.0f);
}

TEST_F(InsuBoxDevicePrimeTest, EndPlayPersistsAcrossRebootAndSubtractsPartialStoppedTakeUp)
{
    // Arrange
    {
        TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
        ASSERT_TRUE(device.setEndPlayCompensationUnits(0.40f));
        ASSERT_EQ(device.setMotorPosition(20.0f), 0);
        ON_CALL(mPosSensor, getPosition()).WillByDefault(Return(20.0f));

        // Start fast retract (reverse move) and stop immediately -> must still arm & persist end-play
        device.startRetract();
        ASSERT_EQ(mTimer.waitForStart(500), 0);
        device.stop();
        ASSERT_TRUE(waitForIdle(device, 1000));
    }

    // Re-create device (simulating reboot): persisted 0.40 U remaining take-up must survive
    TestableInsuBoxDevice rebooted(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_TRUE(rebooted.setEndPlayCompensationUnits(0.40f));
    ON_CALL(mPosSensor, getPosition()).WillByDefault([&]() { return rebooted.getMotorPosition(); });

    // Act - start bolus and stop partway through take-up
    rebooted.startBolus(0.25f);
    ASSERT_EQ(mTimer.waitForStart(500), 0);
    for (uint32_t i = 0; i < 40U && mTimer.state.running; ++i)
    {
        rebooted.tickStep();
    }
    const int32_t stepsAfterPartial = mDriver.state.signedStepCount;
    rebooted.stop();
    ASSERT_TRUE(waitForIdle(rebooted, 1000));

    // Arrange - next bolus must only take up the remaining slack + 0.25 U (not repeat full 0.40 U)
    BolusProgressUpdate lastUpdate = {};
    EXPECT_CALL(mCallback, bolusProgressUpdate(_)).WillRepeatedly([&](const BolusProgressUpdate &u) {
        lastUpdate = u;
    });

    // Act
    rebooted.startBolus(0.25f);
    runOneMotorStep(rebooted); // remainder of take-up
    runOneMotorStep(rebooted); // 0.25 U bolus

    // Assert
    ASSERT_TRUE(waitForIdle(rebooted, 1000));
    EXPECT_TRUE(lastUpdate.completed);
    EXPECT_NEAR(lastUpdate.deliveredAmount, 0.25f, 0.03f);
    // Total forward motion from post-retract position (~20.0 U) is ~0.40 U (take-up) + 0.25 U (bolus), not 0.80 + 0.25
    const auto finalPos = rebooted.getMotorPosition();
    ASSERT_TRUE(finalPos.has_value());
    EXPECT_NEAR(finalPos.value(), 20.65f, 0.06f);
    EXPECT_GT(std::abs(mDriver.state.signedStepCount), std::abs(stepsAfterPartial));
}

TEST_F(InsuBoxDevicePrimeTest, PrimeErrorStillConsumesEndPlayFromDeliveredMotion)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_TRUE(device.setEndPlayCompensationUnits(0.20f));
    ASSERT_EQ(device.setMotorPosition(20.0f), 0);
    EXPECT_CALL(mPosSensor, getPosition()).WillRepeatedly([&]() { return device.getMotorPosition(); });

    // Arm end-play via stopped fast retract
    device.startRetract();
    ASSERT_EQ(mTimer.waitForStart(500), 0);
    device.stop();
    ASSERT_TRUE(waitForIdle(device, 1000));

    // Prime 1.0 U (> 0.20 U end-play), then fail on second sensor read
    EXPECT_CALL(mPosSensor, readRawValues())
        .WillOnce(Return(r2(20000, 20000, 18500, 21000)))
        .WillOnce(Return(std::nullopt));

    // Act
    device.startPrime();
    runOneMotorStep(device);
    ASSERT_TRUE(waitForIdle(device, 1000));

    // Subsequent bolus must NOT repeat end-play take-up (only 1 motor move for 0.25 U)
    const uint32_t startsBeforeBolus = mTimer.state.startCount;
    device.startBolus(0.25f);
    runOneMotorStep(device);

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1000));
    EXPECT_EQ(mTimer.state.startCount - startsBeforeBolus, 1U);
}

TEST_F(InsuBoxDevicePrimeTest, StopDuringBolusSensorReadCancelsBolusBeforeNextChunk)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(10.0f), 0);

    int posReadCount = 0;
    EXPECT_CALL(mPosSensor, getPosition()).WillRepeatedly([&]() -> std::optional<float> {
        posReadCount++;
        if (posReadCount == 2)
        {
            // Simulate stop arriving while bolusTask() is inside mPosSensor.getPosition()
            device.stop();
        }
        return device.getMotorPosition();
    });

    BolusProgressUpdate lastUpdate = {};
    EXPECT_CALL(mCallback, bolusProgressUpdate(_)).WillRepeatedly([&](const BolusProgressUpdate &u) {
        lastUpdate = u;
    });

    // Act
    device.startBolus(1.0f);
    runOneMotorStep(device); // first 0.25 U chunk; second sensor read calls stop()

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1000));
    EXPECT_EQ(mTimer.state.startCount, 1U);
    EXPECT_TRUE(lastUpdate.completed);
    EXPECT_NEAR(lastUpdate.deliveredAmount, 0.25f, 0.03f);
}

TEST_F(InsuBoxDevicePrimeTest, ImmediateStopBeforeBolusWorkRunsReturnsToIdle)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(10.0f), 0);
    ON_CALL(mPosSensor, getPosition()).WillByDefault([&]() { return device.getMotorPosition(); });

    BolusProgressUpdate lastUpdate = {};
    EXPECT_CALL(mCallback, bolusProgressUpdate(_)).WillRepeatedly([&](const BolusProgressUpdate &u) {
        lastUpdate = u;
    });

    // Act - queue bolus and stop immediately before workqueue executes bolusTask()
    device.startBolus(1.0f);
    device.stop();

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1000));
    EXPECT_TRUE(lastUpdate.completed);
    EXPECT_FLOAT_EQ(lastUpdate.deliveredAmount, 0.0f);
    EXPECT_EQ(mTimer.state.startCount, 0U);
}

TEST_F(InsuBoxDevicePrimeTest, FailedRetractAndDisabledCompensationDoNotApplyExtraTakeUp)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_TRUE(device.setEndPlayCompensationUnits(0.40f));
    ASSERT_EQ(device.setMotorPosition(20.0f), 0);
    ON_CALL(mPosSensor, getPosition()).WillByDefault([&]() { return device.getMotorPosition(); });

    // Act - 1. Retract that fails to start must NOT arm end-play take-up
    mDriver.state.setVrefErr = -EIO;
    device.startRetract();
    ASSERT_TRUE(waitForIdle(device, 1000));
    mDriver.state.setVrefErr = 0;

    const uint32_t startsBeforeFirst = mTimer.state.startCount;
    device.startBolus(0.25f);
    runOneMotorStep(device);

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1000));
    EXPECT_EQ(mTimer.state.startCount - startsBeforeFirst, 1U);

    // Arrange - 2. Arm end-play via stopped retract, then disable compensation -> next bolus must NOT take up
    device.startRetract();
    ASSERT_EQ(mTimer.waitForStart(500), 0);
    device.stop();
    ASSERT_TRUE(waitForIdle(device, 1000));

    ASSERT_TRUE(device.setEndPlayCompensationUnits(0.0f));
    const uint32_t startsBeforeSecond = mTimer.state.startCount;

    // Act
    device.startBolus(0.25f);
    runOneMotorStep(device);

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1000));
    EXPECT_EQ(mTimer.state.startCount - startsBeforeSecond, 1U);
}

TEST_F(InsuBoxDevicePrimeTest, FailedRetractSensorReadReportsStandbyStatus)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(5.0f), 0);
    ON_CALL(mPosSensor, getPosition()).WillByDefault(Return(5.0f));

    // Homing sensor read fails immediately -> device must return to IDLE AND notify PumpStatus(STANDBY, primed=false)
    EXPECT_CALL(mPosSensor, readRawValues()).WillOnce(Return(std::nullopt));
    bool sawStandbyUnprimed = false;
    EXPECT_CALL(mCallback, pumpStatusUpdate(_)).WillRepeatedly([&](const PumpStatus &st) {
        if (st.operationalState == OperationalState::STANDBY && st.primed.has_value() && !(*st.primed))
        {
            sawStandbyUnprimed = true;
        }
    });

    // Act
    device.startRetract();

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1000));
    EXPECT_TRUE(sawStandbyUnprimed);
}

TEST_F(InsuBoxDevicePrimeTest, UncalibratedDeviceBlocksBolusAndReportsCalibratedFalse)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(0.0f), 0);
    ON_CALL(mPosSensor, isCalibrated()).WillByDefault(Return(false));
    ON_CALL(mPosSensor, getPosition()).WillByDefault(Return(std::nullopt));

    bool sawUncalibratedStatus = false;
    EXPECT_CALL(mCallback, pumpStatusUpdate(_)).WillRepeatedly([&](const PumpStatus &st) {
        if (st.calibrated.has_value() && !(*st.calibrated))
        {
            sawUncalibratedStatus = true;
        }
    });

    // Act — bolus must be blocked without moving the motor
    const uint32_t startsBefore = mTimer.state.startCount;
    device.startBolus(2.0f, 1700000000);
    k_sleep(K_MSEC(50));

    // Assert
    EXPECT_STREQ(device.getStateName(), "IDLE");
    EXPECT_EQ(mTimer.state.startCount, startsBefore);
    EXPECT_TRUE(sawUncalibratedStatus);
}

TEST_F(InsuBoxDevicePrimeTest, TransientSensorReadFailureAfterHomingOnCalibratedUnitAbortsWithoutRecalibrating)
{
    // Arrange — already calibrated unit whose getPosition() fails transiently after bottom homing
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(2.0f), 0);

    EXPECT_CALL(mPosSensor, isCalibrated()).WillRepeatedly(Return(true));
    EXPECT_CALL(mPosSensor, getPosition()).WillRepeatedly(Return(std::nullopt));
    EXPECT_CALL(mPosSensor, readRawValues())
        .WillOnce(Return(r2(20000, 20000, 18500, 21000)))
        .WillOnce(Return(r2(20000, 20000, 18500, 21005)))
        .WillOnce(Return(r2(20000, 20000, 18500, 21008)));
    EXPECT_CALL(mPosSensor, storePositionToLUT(_, _)).Times(0);

    // Act
    device.startRetract();
    runOneMotorStep(device); // seek 1
    runOneMotorStep(device); // seek 2
    runOneMotorStep(device); // backoff -> getPosition() fails -> must abort to IDLE, NOT enter CAL_SENSOR

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1500));
    EXPECT_FALSE(device.getMotorPosition().has_value());
}

TEST_F(InsuBoxDevicePrimeTest, BolusEmitsOcclusionDetectedWhenPlungerLagsMotorByMoreThan1_25U)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(10.0f), 0);

    // Plunger lags motor by 1.35 U (> 1.25 U occlusion tolerance)
    EXPECT_CALL(mPosSensor, estimatePosition()).WillOnce(Return(PosSensorMath::PositionEstimate{8.65f, 0.02f, false}));

    BolusProgressUpdate lastUpdate = {};
    EXPECT_CALL(mCallback, bolusProgressUpdate(_)).WillOnce([&](const BolusProgressUpdate &u) { lastUpdate = u; });
    EXPECT_CALL(mCallback, hardwareFaultDetected(AnnunciationType::OCCLUSION_DETECTED)).Times(1);

    // Act
    device.startBolus(1.0f);

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1000));
    EXPECT_EQ(mTimer.state.startCount, 0U);
    EXPECT_TRUE(lastUpdate.completed);
    EXPECT_FLOAT_EQ(lastUpdate.deliveredAmount, 0.0f);
}

TEST_F(InsuBoxDevicePrimeTest, BolusAllowsPlungerLagWithin1_25UTolerance)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(10.0f), 0);

    // Plunger lags motor by 1.20 U (<= 1.25 U tolerance)
    ON_CALL(mPosSensor, estimatePosition()).WillByDefault([&]() {
        return PosSensorMath::PositionEstimate{device.getMotorPosition().value() - 1.20f, 0.02f, false};
    });

    EXPECT_CALL(mCallback, hardwareFaultDetected(_)).Times(0);

    BolusProgressUpdate lastUpdate = {};
    EXPECT_CALL(mCallback, bolusProgressUpdate(_)).WillRepeatedly([&](const BolusProgressUpdate &u) {
        lastUpdate = u;
    });

    // Act
    device.startBolus(0.25f);
    runOneMotorStep(device);

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1000));
    EXPECT_TRUE(lastUpdate.completed);
    EXPECT_NEAR(lastUpdate.deliveredAmount, 0.25f, 0.03f);
}

TEST_F(InsuBoxDevicePrimeTest, BolusEmitsMagneticFaultImmediatelyOnMagneticAnomaly)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(10.0f), 0);

    EXPECT_CALL(mPosSensor, estimatePosition()).WillOnce(Return(PosSensorMath::PositionEstimate{10.0f, 0.40f, true}));

    BolusProgressUpdate lastUpdate = {};
    EXPECT_CALL(mCallback, bolusProgressUpdate(_)).WillOnce([&](const BolusProgressUpdate &u) { lastUpdate = u; });
    EXPECT_CALL(mCallback, hardwareFaultDetected(AnnunciationType::MAGNETIC_FAULT)).Times(1);

    // Act
    device.startBolus(1.0f);

    // Assert
    ASSERT_TRUE(waitForIdle(device, 1000));
    EXPECT_EQ(mTimer.state.startCount, 0U);
    EXPECT_TRUE(lastUpdate.completed);
    EXPECT_FLOAT_EQ(lastUpdate.deliveredAmount, 0.0f);
}

TEST_F(InsuBoxDevicePrimeTest, CheckMagneticFieldReturnsOkAnomalyAndPositionMismatch)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(10.0f), 0);

    // Act & Assert — clean reading within tolerance
    EXPECT_CALL(mPosSensor, estimatePosition()).WillOnce(Return(PosSensorMath::PositionEstimate{9.5f, 0.05f, false}));
    EXPECT_EQ(device.checkMagnetic(), MagneticCheckResult::OK);

    // Act & Assert — magnetic anomaly flagged
    EXPECT_CALL(mPosSensor, estimatePosition()).WillOnce(Return(PosSensorMath::PositionEstimate{10.0f, 0.35f, true}));
    EXPECT_EQ(device.checkMagnetic(), MagneticCheckResult::ANOMALY);

    // Act & Assert — no magnetic anomaly, but motor/sensor disagree by > 1.25 U
    EXPECT_CALL(mPosSensor, estimatePosition()).WillOnce(Return(PosSensorMath::PositionEstimate{8.0f, 0.05f, false}));
    EXPECT_EQ(device.checkMagnetic(), MagneticCheckResult::POSITION_MISMATCH);

    // Act & Assert — uncalibrated sensor returns UNAVAILABLE (cannot authorize recovery)
    EXPECT_CALL(mPosSensor, isCalibrated()).WillOnce(Return(false)).WillRepeatedly(Return(true));
    EXPECT_EQ(device.checkMagnetic(), MagneticCheckResult::UNAVAILABLE);

    // Act & Assert — unknown motor position returns UNAVAILABLE (cannot verify agreement)
    device.clearMotorPosition();
    EXPECT_CALL(mPosSensor, estimatePosition()).WillOnce(Return(PosSensorMath::PositionEstimate{9.5f, 0.05f, false}));
    EXPECT_EQ(device.checkMagnetic(), MagneticCheckResult::UNAVAILABLE);
}

TEST_F(InsuBoxDevicePrimeTest, CheckMagneticFieldReturnsUnavailableWhileBusy)
{
    // Arrange
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(10.0f), 0);
    ON_CALL(mPosSensor, estimatePosition()).WillByDefault([&]() {
        return PosSensorMath::PositionEstimate{device.getMotorPosition().value_or(10.0f), 0.02f, false};
    });

    // Act — start a bolus so the device is busy
    device.startBolus(0.25f);
    ASSERT_EQ(mTimer.waitForStart(500), 0);
    const MagneticCheckResult busyResult = device.checkMagnetic();
    device.stop();
    ASSERT_TRUE(waitForIdle(device, 1000));

    // Assert
    EXPECT_EQ(busyResult, MagneticCheckResult::UNAVAILABLE);
}

TEST_F(InsuBoxDevicePrimeTest, InitWithAnomalousHallReadingOmitsReservoirLevelAndFlagsAnomaly)
{
    // Arrange — motor is at 150 U, but Hall sensor reports a flagged anomalous 200 U reading
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(150.0f), 0);
    EXPECT_CALL(mPosSensor, estimatePosition()).WillOnce(Return(PosSensorMath::PositionEstimate{200.0f, 0.45f, true}));

    PumpStatus bootStatus{};
    EXPECT_CALL(mCallback, pumpStatusUpdate(_)).WillOnce([&](const PumpStatus &st) { bootStatus = st; });

    // Act
    device.initDevice();

    // Assert — must NOT publish 100 U or fall back to motor position; must flag magneticAnomaly
    EXPECT_FALSE(bootStatus.reservoirLevel.has_value());
    ASSERT_TRUE(bootStatus.magneticAnomaly.has_value());
    EXPECT_TRUE(*bootStatus.magneticAnomaly);
}

TEST_F(InsuBoxDevicePrimeTest, InitWithMissingSensorEstimateDoesNotFallBackToMotorPosition)
{
    // Arrange — calibrated sensor fails to read at boot; motor position is unverified fallback
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(150.0f), 0);
    EXPECT_CALL(mPosSensor, estimatePosition()).WillOnce(Return(std::nullopt));

    PumpStatus bootStatus{};
    EXPECT_CALL(mCallback, pumpStatusUpdate(_)).WillOnce([&](const PumpStatus &st) { bootStatus = st; });

    // Act
    device.initDevice();

    // Assert
    EXPECT_FALSE(bootStatus.reservoirLevel.has_value());
}

TEST_F(InsuBoxDevicePrimeTest, InitWithoutCalibrationOmitsReservoirLevelInsteadOfFallingBackToMotor)
{
    // Arrange — LUT failed to load (uncalibrated), motor has stale position 200 U
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(200.0f), 0);
    EXPECT_CALL(mPosSensor, isCalibrated()).WillRepeatedly(Return(false));

    PumpStatus bootStatus{};
    EXPECT_CALL(mCallback, pumpStatusUpdate(_)).WillOnce([&](const PumpStatus &st) { bootStatus = st; });

    // Act
    device.initDevice();

    // Assert — must NOT fall back to motor position on boot
    EXPECT_FALSE(bootStatus.reservoirLevel.has_value());
    ASSERT_TRUE(bootStatus.calibrated.has_value());
    EXPECT_FALSE(*bootStatus.calibrated);
}

TEST_F(InsuBoxDevicePrimeTest, PrimeSettleWithMissingEstimateReportsUnprimed)
{
    // Arrange — two low deltas trigger stall, then settled estimatePosition() fails (nullopt)
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(5.0f), 0);
    EXPECT_CALL(mPosSensor, readRawValues())
        .WillOnce(Return(r2(20000, 20000, 18500, 21000)))
        .WillOnce(Return(r2(20000, 20000, 18500, 21005)))
        .WillOnce(Return(r2(20000, 20000, 18500, 21008)));
    EXPECT_CALL(mPosSensor, estimatePosition()).WillOnce(Return(std::nullopt));

    PumpStatus lastStatus{};
    EXPECT_CALL(mCallback, pumpStatusUpdate(_)).WillRepeatedly([&](const PumpStatus &st) { lastStatus = st; });

    // Act
    device.startPrime();
    runOneMotorStep(device);
    runOneMotorStep(device);

    // Assert — missing settle estimate must NOT report primed=true
    ASSERT_TRUE(waitForIdle(device, 1500));
    ASSERT_TRUE(lastStatus.primed.has_value());
    EXPECT_FALSE(*lastStatus.primed);
}

TEST_F(InsuBoxDevicePrimeTest, PrimeAbortsSafelyOnSaturatedSensorWithoutAdvancingOrMarkingPrimed)
{
    // Arrange — constant saturated 1320 G axis (20000 + 13200 = 33200)
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(5.0f), 0);
    const float posBefore = device.getMotorPosition().value();
    EXPECT_CALL(mPosSensor, readRawValues()).WillRepeatedly(Return(r2(33200, 20000, 18500, 21000)));
    EXPECT_CALL(mCallback, hardwareFaultDetected(AnnunciationType::MAGNETIC_FAULT)).Times(1);

    PumpStatus lastStatus{};
    EXPECT_CALL(mCallback, pumpStatusUpdate(_)).WillRepeatedly([&](const PumpStatus &st) { lastStatus = st; });

    // Act
    device.startPrime();

    // Assert — 0 motor steps, unprimed, motor coordinate unchanged
    ASSERT_TRUE(waitForIdle(device, 1500));
    EXPECT_EQ(mTimer.state.startCount, 0U);
    ASSERT_TRUE(lastStatus.primed.has_value());
    EXPECT_FALSE(*lastStatus.primed);
    ASSERT_TRUE(device.getMotorPosition().has_value());
    EXPECT_FLOAT_EQ(*device.getMotorPosition(), posBefore);
}

TEST_F(InsuBoxDevicePrimeTest, PrimeSettleAbortsSafelyOnAnomalousSettledEstimateWithoutSyncingMotor)
{
    // Arrange — valid raw readings stall normally, but settled estimate is flagged anomalous at 90 U
    TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
    ASSERT_EQ(device.setMotorPosition(5.0f), 0);
    EXPECT_CALL(mPosSensor, readRawValues())
        .WillOnce(Return(r2(20000, 20000, 18500, 21000)))
        .WillOnce(Return(r2(20000, 20000, 18500, 21005)))
        .WillOnce(Return(r2(20000, 20000, 18500, 21008)));
    EXPECT_CALL(mPosSensor, estimatePosition()).WillOnce(Return(PosSensorMath::PositionEstimate{90.0f, 0.40f, true}));
    EXPECT_CALL(mCallback, hardwareFaultDetected(AnnunciationType::MAGNETIC_FAULT)).Times(1);

    PumpStatus lastStatus{};
    EXPECT_CALL(mCallback, pumpStatusUpdate(_)).WillRepeatedly([&](const PumpStatus &st) { lastStatus = st; });

    // Act
    device.startPrime();
    runOneMotorStep(device);
    runOneMotorStep(device);

    // Assert — must remain unprimed and NOT sync motor coordinate to 90 U
    ASSERT_TRUE(waitForIdle(device, 1500));
    ASSERT_TRUE(lastStatus.primed.has_value());
    EXPECT_FALSE(*lastStatus.primed);
    ASSERT_TRUE(device.getMotorPosition().has_value());
    EXPECT_LT(*device.getMotorPosition(), 10.0f);
}

TEST_F(InsuBoxDevicePrimeTest, BolusAbortReportsHardwareFaultBeforeCompletionProgress)
{
    struct AbortCase
    {
        std::optional<PosSensorMath::PositionEstimate> secondEstimate;
        AnnunciationType expectedFault;
    };
    const AbortCase cases[] = {
        {PosSensorMath::PositionEstimate{10.25f, 0.40f, true}, AnnunciationType::MAGNETIC_FAULT},
        {PosSensorMath::PositionEstimate{8.50f, 0.02f, false}, AnnunciationType::OCCLUSION_DETECTED},
        {PosSensorMath::PositionEstimate{12.50f, 0.02f, false}, AnnunciationType::MECHANICAL_ISSUE},
        {std::nullopt, AnnunciationType::MECHANICAL_ISSUE},
    };

    for (const auto &tc : cases)
    {
        // Arrange
        mDriver.reset();
        mTimer.reset();
        TestableInsuBoxDevice device(mCallback, mDriver, mTimer, mPosSensor);
        ASSERT_EQ(device.setMotorPosition(10.0f), 0);

        // First chunk (~0.25 U) passes health check; second check triggers the fault
        EXPECT_CALL(mPosSensor, estimatePosition())
            .WillOnce(Return(PosSensorMath::PositionEstimate{10.0f, 0.02f, false}))
            .WillOnce(Return(tc.secondEstimate));

        std::vector<const char *> events;
        BolusProgressUpdate finalProgress{};
        EXPECT_CALL(mCallback, hardwareFaultDetected(tc.expectedFault)).WillOnce([&](AnnunciationType) {
            events.push_back("fault");
        });
        EXPECT_CALL(mCallback, bolusProgressUpdate(_)).WillRepeatedly([&](const BolusProgressUpdate &u) {
            if (u.completed)
            {
                events.push_back("completed");
                finalProgress = u;
            }
        });

        // Act
        device.startBolus(1.0f);
        runOneMotorStep(device);
        ASSERT_TRUE(waitForIdle(device, 1000));

        // Assert — fault callback strictly precedes completed bolus progress, delivered units preserved
        ASSERT_EQ(events.size(), 2U);
        EXPECT_STREQ(events[0], "fault");
        EXPECT_STREQ(events[1], "completed");
        EXPECT_TRUE(finalProgress.completed);
        EXPECT_NEAR(finalProgress.deliveredAmount, 0.25f, 0.03f);
    }
}
