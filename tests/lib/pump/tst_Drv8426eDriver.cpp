#include "Drv8426eDriver.h"
#include "mocks/MockGpio.h"
#include <pump/insubox/motor/IStepTimer.h>
#include <pump/insubox/motor/Motor.h>

#include <errno.h>
#include <gtest/gtest.h>
#include <utils/ZmsStorage.h>

#include <string>
#include <vector>

namespace
{
    constexpr gpio_pin_t PIN_APH = 0U;
    constexpr gpio_pin_t PIN_AEN = 1U;
    constexpr gpio_pin_t PIN_BPH = 2U;
    constexpr gpio_pin_t PIN_BEN = 3U;
    constexpr gpio_pin_t PIN_SLEEP = 4U;
    constexpr gpio_pin_t PIN_FAULT = 5U;
    constexpr gpio_pin_t PIN_VAUX = 6U;

    const struct device sFakeGpioPort = {};
    const struct device sFakePwmDev = {};

    struct GpioSimState
    {
        bool aph = false;
        bool aen = false;
        bool bph = false;
        bool ben = false;
        bool sleeping = true;
        bool vauxEnabled = false;
        bool faultPinActive = false;
        uint32_t pinToggleCount = 0U;
        uint32_t lastVrefPeriodNs = 0U;
        uint32_t lastVrefPulseNs = 0U;
        struct gpio_callback *registeredFaultCb = nullptr;
        std::vector<std::string> events;
    };

    GpioSimState *sSim = nullptr;

    int fakeGpioPinSetDt(const struct gpio_dt_spec *spec, int value)
    {
        if (sSim == nullptr || spec == nullptr)
        {
            return -EINVAL;
        }
        const bool high = (value != 0);
        switch (spec->pin)
        {
        case PIN_APH:
            if (sSim->aph != high)
            {
                sSim->pinToggleCount++;
            }
            sSim->aph = high;
            sSim->events.push_back(high ? "aph=1" : "aph=0");
            break;
        case PIN_AEN:
            sSim->aen = high;
            sSim->events.push_back(high ? "aen=1" : "aen=0");
            break;
        case PIN_BPH:
            if (sSim->bph != high)
            {
                sSim->pinToggleCount++;
            }
            sSim->bph = high;
            sSim->events.push_back(high ? "bph=1" : "bph=0");
            break;
        case PIN_BEN:
            sSim->ben = high;
            sSim->events.push_back(high ? "ben=1" : "ben=0");
            break;
        case PIN_SLEEP:
            sSim->sleeping = high;
            sSim->events.push_back(high ? "sleep=1" : "sleep=0");
            if (high)
            {
                // Hardware DRV8426E clears its latched internal nFAULT when nSLEEP goes low.
                sSim->faultPinActive = false;
            }
            break;
        case PIN_VAUX:
            sSim->vauxEnabled = high;
            sSim->events.push_back(high ? "vaux=1" : "vaux=0");
            break;
        default:
            break;
        }
        return 0;
    }

    int fakeGpioPinGetDt(const struct gpio_dt_spec *spec)
    {
        if (sSim == nullptr || spec == nullptr)
        {
            return -EINVAL;
        }
        if (spec->pin == PIN_FAULT)
        {
            return sSim->faultPinActive ? 1 : 0;
        }
        return 0;
    }

    void fakeGpioInitCallback(struct gpio_callback *cb, gpio_callback_handler_t handler, gpio_port_pins_t pinMask)
    {
        if (cb != nullptr)
        {
            cb->handler = handler;
            cb->pin_mask = pinMask;
        }
    }

    int fakeGpioAddCallbackDt(const struct gpio_dt_spec *spec, struct gpio_callback *cb)
    {
        (void)spec;
        if (sSim != nullptr)
        {
            sSim->registeredFaultCb = cb;
        }
        return 0;
    }

    int fakePwmSetDt(const struct pwm_dt_spec *spec, uint32_t period, uint32_t pulse)
    {
        (void)spec;
        if (sSim != nullptr)
        {
            sSim->lastVrefPeriodNs = period;
            sSim->lastVrefPulseNs = pulse;
        }
        return 0;
    }

    Drv8426eConfig makeTestConfig()
    {
        return Drv8426eConfig{
            {&sFakeGpioPort, PIN_APH, 0U},  {&sFakeGpioPort, PIN_AEN, 0U},   {&sFakeGpioPort, PIN_BPH, 0U},
            {&sFakeGpioPort, PIN_BEN, 0U},  {&sFakeGpioPort, PIN_SLEEP, 0U}, {&sFakeGpioPort, PIN_FAULT, 0U},
            {&sFakeGpioPort, PIN_VAUX, 0U}, {&sFakePwmDev, 0U, 10000U, 0U},
        };
    }

    class StubStepTimer final : public IStepTimer
    {
    public:
        int start(uint32_t delayNs) override
        {
            (void)delayNs;
            return 0;
        }

        int scheduleNext(uint32_t delayNs) override
        {
            (void)delayNs;
            return 0;
        }

        int stop() override
        {
            return 0;
        }
    };

    class RecordingMotorCallback final : public IMotorCallback
    {
    public:
        void onMotorCompleted(float delivered, float position, bool stopped, bool error) override
        {
            (void)delivered;
            (void)position;
            (void)stopped;
            (void)error;
        }
    };

    struct FaultCounter
    {
        int calls = 0;
        static void onFault(void *ctx)
        {
            if (ctx != nullptr)
            {
                static_cast<FaultCounter *>(ctx)->calls++;
            }
        }
    };

    class Drv8426eDriverTest : public ::testing::Test
    {
    protected:
        MockZephyrGpioPwm mMockHw;
        GpioSimState mSim;
        FaultCounter mFaultCounter;

        void SetUp() override
        {
            mMockHw.setup();
            mSim = GpioSimState{};
            sSim = &mSim;

            gpio_is_ready_dt_fake.return_val = true;
            pwm_is_ready_dt_fake.return_val = true;
            gpio_pin_set_dt_fake.custom_fake = fakeGpioPinSetDt;
            gpio_pin_get_dt_fake.custom_fake = fakeGpioPinGetDt;
            gpio_init_callback_fake.custom_fake = fakeGpioInitCallback;
            gpio_add_callback_dt_fake.custom_fake = fakeGpioAddCallbackDt;
            pwm_set_dt_fake.custom_fake = fakePwmSetDt;

            (void)ZmsStorage::getDefault().init();
            (void)ZmsStorage::getDefault().remove(StorageKey::MOTOR_PHASE);
        }

        void TearDown() override
        {
            sSim = nullptr;
        }
    };
} // namespace

TEST_F(Drv8426eDriverTest, GrayCodeForwardAndReverseTogglesSinglePinPerStep)
{
    // Arrange
    Drv8426eDriver driver(makeTestConfig(), FaultCounter::onFault, &mFaultCounter);
    ASSERT_EQ(driver.setSleep(false), 0);
    ASSERT_EQ(driver.setEnable(true), 0);
    ASSERT_EQ(driver.currentPhase(), 0U);
    ASSERT_FALSE(mSim.aph);
    ASSERT_FALSE(mSim.bph);

    // Act & Assert — 4 forward full steps: (0,0) -> (0,1) -> (1,1) -> (1,0) -> (0,0)
    const bool expectedFwdAph[4] = {false, true, true, false};
    const bool expectedFwdBph[4] = {true, true, false, false};
    ASSERT_EQ(driver.setDirection(true), 0);
    for (int stepIndex = 0; stepIndex < 4; ++stepIndex)
    {
        mSim.pinToggleCount = 0U;
        ASSERT_EQ(driver.pulseStep(), 0);
        EXPECT_EQ(mSim.pinToggleCount, 1U);
        EXPECT_EQ(mSim.aph, expectedFwdAph[stepIndex]);
        EXPECT_EQ(mSim.bph, expectedFwdBph[stepIndex]);
        EXPECT_EQ(driver.currentPhase(), static_cast<uint8_t>((stepIndex + 1) & 3));
    }

    // Act & Assert — 4 reverse full steps: (0,0) -> (1,0) -> (1,1) -> (0,1) -> (0,0)
    const bool expectedRevAph[4] = {true, true, false, false};
    const bool expectedRevBph[4] = {false, true, true, false};
    ASSERT_EQ(driver.setDirection(false), 0);
    for (int stepIndex = 0; stepIndex < 4; ++stepIndex)
    {
        mSim.pinToggleCount = 0U;
        ASSERT_EQ(driver.pulseStep(), 0);
        EXPECT_EQ(mSim.pinToggleCount, 1U);
        EXPECT_EQ(mSim.aph, expectedRevAph[stepIndex]);
        EXPECT_EQ(mSim.bph, expectedRevBph[stepIndex]);
    }
    EXPECT_EQ(driver.currentPhase(), 0U);
}

TEST_F(Drv8426eDriverTest, WakeAndSleepEnforcePowerSequencingAndWakeDelay)
{
    // Arrange
    Drv8426eDriver driver(makeTestConfig(), FaultCounter::onFault, &mFaultCounter);
    mSim.events.clear();

    // Act
    const int64_t beforeWakeMs = k_uptime_get();
    ASSERT_EQ(driver.setSleep(false), 0);
    const int64_t wakeElapsedMs = k_uptime_get() - beforeWakeMs;
    ASSERT_EQ(driver.setEnable(true), 0);
    ASSERT_EQ(driver.setSleep(true), 0);

    // Assert — V_AUX up before nSLEEP=1, t_WAKE >= 1.2 ms, and nSLEEP=0 before V_AUX=0
    const std::vector<std::string> expected = {
        "vaux=1", "sleep=0", "aph=0", "bph=0", "aen=1", "ben=1", "aen=0", "ben=0", "sleep=1", "vaux=0",
    };
    EXPECT_EQ(mSim.events, expected);
    EXPECT_GE(Drv8426eDriver::WAKE_TIME_US, 1200U);
    EXPECT_GE(wakeElapsedMs, 6);
}

TEST_F(Drv8426eDriverTest, PersistsAndRestoresElectricalPhaseAcrossReinstantiation)
{
    // Arrange
    {
        Drv8426eDriver firstDriver(makeTestConfig(), FaultCounter::onFault, &mFaultCounter);
        ASSERT_EQ(firstDriver.setSleep(false), 0);
        ASSERT_EQ(firstDriver.setEnable(true), 0);
        ASSERT_EQ(firstDriver.setDirection(true), 0);
        ASSERT_EQ(firstDriver.pulseStep(), 0);
        ASSERT_EQ(firstDriver.pulseStep(), 0); // Phase 2: (APH=1, BPH=1)
        ASSERT_EQ(firstDriver.setSleep(true), 0);
    }

    // Act — reinstantiate driver to reload persisted ib/phase from Zephyr NVS settings
    Drv8426eDriver secondDriver(makeTestConfig(), FaultCounter::onFault, &mFaultCounter);
    mSim.aph = false;
    mSim.bph = false;
    ASSERT_EQ(secondDriver.setSleep(false), 0);
    ASSERT_EQ(secondDriver.setEnable(true), 0);

    // Assert
    EXPECT_EQ(secondDriver.currentPhase(), 2U);
    EXPECT_TRUE(mSim.aph);
    EXPECT_TRUE(mSim.bph);
    EXPECT_TRUE(mSim.aen);
    EXPECT_TRUE(mSim.ben);
}

TEST_F(Drv8426eDriverTest, LatchesFaultBeforeAssertingSleepSoFaultIsNeverSilentlyCleared)
{
    // Arrange
    Drv8426eDriver driver(makeTestConfig(), FaultCounter::onFault, &mFaultCounter);
    ASSERT_EQ(driver.setSleep(false), 0);
    ASSERT_EQ(driver.setEnable(true), 0);
    mSim.faultPinActive = true;

    // Act
    ASSERT_EQ(driver.setSleep(true), 0);

    // Assert — hardware pin was cleared by nSLEEP=0, yet fault remains latched and callback fired
    EXPECT_FALSE(mSim.faultPinActive);
    EXPECT_EQ(mFaultCounter.calls, 1);
    EXPECT_TRUE(driver.hasLatchedFault());

    bool faultActive = false;
    EXPECT_EQ(driver.isFaultActive(faultActive), 0);
    EXPECT_TRUE(faultActive);

    // Act — explicit clear resets the latch
    driver.clearLatchedFault();

    // Assert
    EXPECT_FALSE(driver.hasLatchedFault());
    EXPECT_EQ(driver.isFaultActive(faultActive), 0);
    EXPECT_FALSE(faultActive);
}

TEST_F(Drv8426eDriverTest, FaultIrqLatchesWithoutDoubleNotifyingOnSleep)
{
    // Arrange
    Drv8426eDriver driver(makeTestConfig(), FaultCounter::onFault, &mFaultCounter);
    ASSERT_EQ(driver.setSleep(false), 0);
    ASSERT_EQ(driver.enableFaultIrq(), 0);
    ASSERT_NE(mSim.registeredFaultCb, nullptr);
    ASSERT_NE(mSim.registeredFaultCb->handler, nullptr);

    // Act — fire GPIO fault callback directly as ISR would
    mSim.faultPinActive = true;
    mSim.registeredFaultCb->handler(&sFakeGpioPort, mSim.registeredFaultCb, BIT(PIN_FAULT));
    ASSERT_EQ(driver.setSleep(true), 0);

    // Assert
    EXPECT_EQ(mFaultCounter.calls, 1);
    EXPECT_TRUE(driver.hasLatchedFault());
}

TEST_F(Drv8426eDriverTest, RejectsUnsupportedMicrostepAndInvalidVref)
{
    // Arrange
    Drv8426eDriver driver(makeTestConfig(), FaultCounter::onFault, &mFaultCounter);

    // Act & Assert
    EXPECT_EQ(driver.setMicrostep(MicrostepMode::Full), 0);
    EXPECT_EQ(driver.setMicrostep(MicrostepMode::Half), -ENOTSUP);
    EXPECT_EQ(driver.setVrefPwm(0U, 0U), -EINVAL);
    EXPECT_EQ(driver.setVrefPwm(10000U, 10001U), -EINVAL);
    EXPECT_EQ(driver.setVrefPwm(10000U, 4590U), 0);
    EXPECT_EQ(mSim.lastVrefPeriodNs, 10000U);
    EXPECT_EQ(mSim.lastVrefPulseNs, 4590U);
    EXPECT_EQ(driver.stepAlignment(), 1U);
    EXPECT_EQ(driver.ratedVrefDutyPerMille(), Drv8426eDriver::RATED_VREF_DUTY_PER_MILLE);
}

TEST_F(Drv8426eDriverTest, MotorUsesSingleFullStepAlignmentAndDrv8426eVrefAndStepCap)
{
    // Arrange
    StubStepTimer timer;
    RecordingMotorCallback callback;
    Drv8426eDriver driver(makeTestConfig(), FaultCounter::onFault, &mFaultCounter);
    Motor motor(callback, driver, timer);
    ASSERT_EQ(motor.setPosition(0.0f), 0);

    // Act — request 0.00535 U (1 full step on 1:50, 6 full steps on 1:298).
    // Under 4-step DRV8428 alignment on 1:50 this would quantize to zero; DRV8426E accepts it.
    constexpr float singleFullStepUnits = 0.00535f;
    EXPECT_FALSE(motor.quantizesToZeroSteps(singleFullStepUnits));
    const int deliverErr = motor.deliver(singleFullStepUnits, 50U, 100U);

    // Assert — VREF uses DRV8426E 45.9% duty (4590 ns at 100% power)
    EXPECT_EQ(deliverErr, 0);
    EXPECT_EQ(mSim.lastVrefPeriodNs, 10000U);
    EXPECT_EQ(mSim.lastVrefPulseNs, 4590U);
    motor.stop();
    k_msleep(20);

    // Act — request runaway move beyond reservoir + margin step cap
    const int runawayErr = motor.deliver(1000.0f, 50U, 100U);

    // Assert
    EXPECT_EQ(runawayErr, -ERANGE);
}

TEST_F(Drv8426eDriverTest, RebootRestoresBothPlungerPositionAndPhaseRegardlessOfWriteOrder)
{
    // Arrange — write plunger position first, then execute a phase-changing move that writes phase second.
    (void)ZmsStorage::getDefault().remove(StorageKey::MOTOR_PLUNGER_POS);
    (void)ZmsStorage::getDefault().remove(StorageKey::MOTOR_PHASE);
    StubStepTimer timer;
    RecordingMotorCallback callback;
    {
        Drv8426eDriver firstDriver(makeTestConfig(), FaultCounter::onFault, &mFaultCounter);
        Motor firstMotor(callback, firstDriver, timer);
        ASSERT_EQ(firstMotor.setPosition(42.0f), 0); // Creates ib/plPos first

        ASSERT_EQ(firstDriver.setSleep(false), 0);
        ASSERT_EQ(firstDriver.setEnable(true), 0);
        ASSERT_EQ(firstDriver.setDirection(true), 0);
        ASSERT_EQ(firstDriver.pulseStep(), 0);    // Phase 1
        ASSERT_EQ(firstDriver.setSleep(true), 0); // Creates ib/phase second
    }

    // Act — simulate reboot by recreating both driver and Motor
    Drv8426eDriver secondDriver(makeTestConfig(), FaultCounter::onFault, &mFaultCounter);
    Motor secondMotor(callback, secondDriver, timer);

    // Assert — both ib/phase and ib/plPos survive reboot
    EXPECT_EQ(secondDriver.currentPhase(), 1U);
    ASSERT_TRUE(secondMotor.getPosition().has_value());
    EXPECT_NEAR(secondMotor.getPosition().value(), 42.0f, 0.02f);
}

TEST_F(Drv8426eDriverTest, MotorRejectsOversizedFiniteRequestWithoutEnergizingDriver)
{
    // Arrange — 22,967,740.0f U * 187 steps/U wraps 32-bit int to 84 steps if narrowed before cap check.
    StubStepTimer timer;
    RecordingMotorCallback callback;
    Drv8426eDriver driver(makeTestConfig(), FaultCounter::onFault, &mFaultCounter);
    Motor motor(callback, driver, timer);
    ASSERT_EQ(motor.setPosition(10.0f), 0);
    mSim.events.clear();

    // Act
    const int deliverErr = motor.deliver(22967740.0f, 50U, 100U);
    const int moveErr = motor.moveToPosition(22967740.0f, 50U, 100U);
    const int negMoveErr = motor.moveToPosition(-22967740.0f, 50U, 100U);

    // Assert — all rejected with -ERANGE and driver was never woken or energized
    EXPECT_EQ(deliverErr, -ERANGE);
    EXPECT_EQ(moveErr, -ERANGE);
    EXPECT_EQ(negMoveErr, -ERANGE);
    EXPECT_TRUE(mSim.events.empty());
    EXPECT_TRUE(mSim.sleeping);
    EXPECT_FALSE(mSim.vauxEnabled);
}
