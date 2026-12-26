#include "Drv8426eDriver.h"
#include <pump/insubox/motor/IStepTimer.h>
#include <pump/insubox/motor/Motor.h>

#include <errno.h>
#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace
{
    class FakeDrv8426eHal final : public IDrv8426eHal
    {
    public:
        int initResult = 0;
        int setAphResult = 0;
        int setAenResult = 0;
        int setBphResult = 0;
        int setBenResult = 0;
        int setSleepResult = 0;
        int setVauxResult = 0;
        int setVrefResult = 0;
        int readFaultResult = 0;
        int savePhaseResult = 0;

        bool aph = false;
        bool aen = false;
        bool bph = false;
        bool ben = false;
        bool sleeping = true;
        bool vauxEnabled = false;
        bool faultPinActive = false;
        bool faultIrqEnabled = false;
        uint32_t lastVrefPeriodNs = 0U;
        uint32_t lastVrefPulseNs = 0U;

        bool hasSavedPhase = false;
        uint8_t savedPhase = 0U;
        uint32_t savePhaseCount = 0U;
        uint32_t pinToggleCount = 0U;

        FaultIrqCallback irqCb = nullptr;
        void *irqCtx = nullptr;
        std::vector<std::string> events;

        int init(FaultIrqCallback onFault, void *ctx) override
        {
            irqCb = onFault;
            irqCtx = ctx;
            events.push_back("init");
            return initResult;
        }

        void deinit() override
        {
            events.push_back("deinit");
        }

        int setAph(bool high) override
        {
            if (setAphResult != 0)
            {
                return setAphResult;
            }
            if (aph != high)
            {
                pinToggleCount++;
            }
            aph = high;
            events.push_back(high ? "aph=1" : "aph=0");
            return 0;
        }

        int setAen(bool enabled) override
        {
            if (setAenResult != 0)
            {
                return setAenResult;
            }
            aen = enabled;
            events.push_back(enabled ? "aen=1" : "aen=0");
            return 0;
        }

        int setBph(bool high) override
        {
            if (setBphResult != 0)
            {
                return setBphResult;
            }
            if (bph != high)
            {
                pinToggleCount++;
            }
            bph = high;
            events.push_back(high ? "bph=1" : "bph=0");
            return 0;
        }

        int setBen(bool enabled) override
        {
            if (setBenResult != 0)
            {
                return setBenResult;
            }
            ben = enabled;
            events.push_back(enabled ? "ben=1" : "ben=0");
            return 0;
        }

        int setSleep(bool sleepState) override
        {
            if (setSleepResult != 0)
            {
                return setSleepResult;
            }
            sleeping = sleepState;
            events.push_back(sleepState ? "sleep=1" : "sleep=0");
            if (sleepState)
            {
                // Hardware DRV8426E clears its latched internal nFAULT when nSLEEP goes low.
                faultPinActive = false;
            }
            return 0;
        }

        int setVauxEnable(bool enabled) override
        {
            if (setVauxResult != 0)
            {
                return setVauxResult;
            }
            vauxEnabled = enabled;
            events.push_back(enabled ? "vaux=1" : "vaux=0");
            return 0;
        }

        int setVrefPwm(uint32_t periodNs, uint32_t pulseNs) override
        {
            if (setVrefResult != 0)
            {
                return setVrefResult;
            }
            lastVrefPeriodNs = periodNs;
            lastVrefPulseNs = pulseNs;
            events.push_back("vref");
            return 0;
        }

        int enableFaultIrq() override
        {
            faultIrqEnabled = true;
            events.push_back("irq=1");
            return 0;
        }

        int disableFaultIrq() override
        {
            faultIrqEnabled = false;
            events.push_back("irq=0");
            return 0;
        }

        int readFaultPin(bool &faulted) const override
        {
            if (readFaultResult != 0)
            {
                return readFaultResult;
            }
            faulted = faultPinActive;
            return 0;
        }

        void sleepUs(uint32_t delayUs) override
        {
            events.push_back("sleepUs:" + std::to_string(delayUs));
        }

        int loadPhase(uint8_t &phase) override
        {
            if (!hasSavedPhase)
            {
                return -ENOENT;
            }
            phase = savedPhase;
            return 0;
        }

        int savePhase(uint8_t phase) override
        {
            if (savePhaseResult != 0)
            {
                return savePhaseResult;
            }
            hasSavedPhase = true;
            savedPhase = phase;
            savePhaseCount++;
            events.push_back("savePhase:" + std::to_string(phase));
            return 0;
        }

        void triggerFaultIrq()
        {
            faultPinActive = true;
            if (irqCb != nullptr)
            {
                irqCb(irqCtx);
            }
        }
    };

    class StubStepTimer final : public IStepTimer
    {
    public:
        bool running = false;
        uint32_t startCount = 0U;
        uint32_t scheduleCount = 0U;

        int start(uint32_t delayNs) override
        {
            (void)delayNs;
            running = true;
            startCount++;
            return 0;
        }

        int scheduleNext(uint32_t delayNs) override
        {
            (void)delayNs;
            scheduleCount++;
            return 0;
        }

        int stop() override
        {
            running = false;
            return 0;
        }
    };

    class RecordingMotorCallback final : public IMotorCallback
    {
    public:
        int count = 0;
        float lastDelivered = 0.0f;
        float lastPosition = 0.0f;
        bool lastStopped = false;
        bool lastError = false;

        void onMotorCompleted(float delivered, float position, bool stopped, bool error) override
        {
            count++;
            lastDelivered = delivered;
            lastPosition = position;
            lastStopped = stopped;
            lastError = error;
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
} // namespace

TEST(Drv8426eDriver, GrayCodeForwardAndReverseTogglesSinglePinPerStep)
{
    // Arrange
    FakeDrv8426eHal hal;
    FaultCounter faultCounter;
    Drv8426eDriver driver(hal, FaultCounter::onFault, &faultCounter);
    ASSERT_EQ(driver.setSleep(false), 0);
    ASSERT_EQ(driver.setEnable(true), 0);
    ASSERT_EQ(driver.currentPhase(), 0U);
    ASSERT_FALSE(hal.aph);
    ASSERT_FALSE(hal.bph);

    // Act & Assert — 4 forward full steps: (0,0) -> (0,1) -> (1,1) -> (1,0) -> (0,0)
    const bool expectedFwdAph[4] = {false, true, true, false};
    const bool expectedFwdBph[4] = {true, true, false, false};
    ASSERT_EQ(driver.setDirection(true), 0);
    for (int stepIndex = 0; stepIndex < 4; ++stepIndex)
    {
        hal.pinToggleCount = 0U;
        ASSERT_EQ(driver.pulseStep(), 0);
        EXPECT_EQ(hal.pinToggleCount, 1U);
        EXPECT_EQ(hal.aph, expectedFwdAph[stepIndex]);
        EXPECT_EQ(hal.bph, expectedFwdBph[stepIndex]);
        EXPECT_EQ(driver.currentPhase(), static_cast<uint8_t>((stepIndex + 1) & 3));
    }

    // Act & Assert — 4 reverse full steps: (0,0) -> (1,0) -> (1,1) -> (0,1) -> (0,0)
    const bool expectedRevAph[4] = {true, true, false, false};
    const bool expectedRevBph[4] = {false, true, true, false};
    ASSERT_EQ(driver.setDirection(false), 0);
    for (int stepIndex = 0; stepIndex < 4; ++stepIndex)
    {
        hal.pinToggleCount = 0U;
        ASSERT_EQ(driver.pulseStep(), 0);
        EXPECT_EQ(hal.pinToggleCount, 1U);
        EXPECT_EQ(hal.aph, expectedRevAph[stepIndex]);
        EXPECT_EQ(hal.bph, expectedRevBph[stepIndex]);
    }
    EXPECT_EQ(driver.currentPhase(), 0U);
}

TEST(Drv8426eDriver, WakeAndSleepEnforcePowerSequencingAndWakeDelay)
{
    // Arrange
    FakeDrv8426eHal hal;
    FaultCounter faultCounter;
    Drv8426eDriver driver(hal, FaultCounter::onFault, &faultCounter);
    hal.events.clear();

    // Act
    ASSERT_EQ(driver.setSleep(false), 0);
    ASSERT_EQ(driver.setEnable(true), 0);
    ASSERT_EQ(driver.setSleep(true), 0);

    // Assert — V_AUX up + settle before nSLEEP=1 + t_WAKE >= 1.2 ms; nSLEEP=0 before V_AUX=0
    const std::vector<std::string> expected = {
        "vaux=1",  "sleepUs:" + std::to_string(Drv8426eDriver::VAUX_SETTLE_TIME_US),
        "sleep=0", "sleepUs:" + std::to_string(Drv8426eDriver::WAKE_TIME_US),
        "aph=0",   "bph=0",
        "aen=1",   "ben=1",
        "aen=0",   "ben=0",
        "sleep=1", "vaux=0",
    };
    EXPECT_EQ(hal.events, expected);
    EXPECT_GE(Drv8426eDriver::WAKE_TIME_US, 1200U);
}

TEST(Drv8426eDriver, PersistsAndRestoresElectricalPhaseAcrossReinstantiation)
{
    // Arrange
    FakeDrv8426eHal hal;
    FaultCounter faultCounter;
    {
        Drv8426eDriver firstDriver(hal, FaultCounter::onFault, &faultCounter);
        ASSERT_EQ(firstDriver.setSleep(false), 0);
        ASSERT_EQ(firstDriver.setEnable(true), 0);
        ASSERT_EQ(firstDriver.setDirection(true), 0);
        ASSERT_EQ(firstDriver.pulseStep(), 0);
        ASSERT_EQ(firstDriver.pulseStep(), 0); // Phase 2: (APH=1, BPH=1)
        ASSERT_EQ(firstDriver.setSleep(true), 0);
    }

    // Act — simulate reboot by creating a new driver backed by the same persisted HAL
    Drv8426eDriver secondDriver(hal, FaultCounter::onFault, &faultCounter);
    hal.aph = false;
    hal.bph = false;
    ASSERT_EQ(secondDriver.setSleep(false), 0);
    ASSERT_EQ(secondDriver.setEnable(true), 0);

    // Assert
    EXPECT_TRUE(hal.hasSavedPhase);
    EXPECT_EQ(hal.savedPhase, 2U);
    EXPECT_EQ(secondDriver.currentPhase(), 2U);
    EXPECT_TRUE(hal.aph);
    EXPECT_TRUE(hal.bph);
    EXPECT_TRUE(hal.aen);
    EXPECT_TRUE(hal.ben);
}

TEST(Drv8426eDriver, LatchesFaultBeforeAssertingSleepSoFaultIsNeverSilentlyCleared)
{
    // Arrange
    FakeDrv8426eHal hal;
    FaultCounter faultCounter;
    Drv8426eDriver driver(hal, FaultCounter::onFault, &faultCounter);
    ASSERT_EQ(driver.setSleep(false), 0);
    ASSERT_EQ(driver.setEnable(true), 0);
    // Simulate nFAULT asserting just before sleep (e.g. after IRQ masked)
    hal.faultPinActive = true;

    // Act
    ASSERT_EQ(driver.setSleep(true), 0);

    // Assert — hardware pin was cleared by nSLEEP=0, yet fault remains latched and callback fired
    EXPECT_FALSE(hal.faultPinActive);
    EXPECT_EQ(faultCounter.calls, 1);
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

TEST(Drv8426eDriver, FaultIrqLatchesWithoutDoubleNotifyingOnSleep)
{
    // Arrange
    FakeDrv8426eHal hal;
    FaultCounter faultCounter;
    Drv8426eDriver driver(hal, FaultCounter::onFault, &faultCounter);
    ASSERT_EQ(driver.setSleep(false), 0);
    ASSERT_EQ(driver.enableFaultIrq(), 0);

    // Act
    hal.triggerFaultIrq();
    ASSERT_EQ(driver.setSleep(true), 0);

    // Assert
    EXPECT_EQ(faultCounter.calls, 1);
    EXPECT_TRUE(driver.hasLatchedFault());
}

TEST(Drv8426eDriver, RejectsUnsupportedMicrostepAndInvalidVref)
{
    // Arrange
    FakeDrv8426eHal hal;
    FaultCounter faultCounter;
    Drv8426eDriver driver(hal, FaultCounter::onFault, &faultCounter);

    // Act & Assert
    EXPECT_EQ(driver.setMicrostep(MicrostepMode::Full), 0);
    EXPECT_EQ(driver.setMicrostep(MicrostepMode::Half), -ENOTSUP);
    EXPECT_EQ(driver.setVrefPwm(0U, 0U), -EINVAL);
    EXPECT_EQ(driver.setVrefPwm(10000U, 10001U), -EINVAL);
    EXPECT_EQ(driver.setVrefPwm(10000U, 4590U), 0);
    EXPECT_EQ(hal.lastVrefPeriodNs, 10000U);
    EXPECT_EQ(hal.lastVrefPulseNs, 4590U);
    EXPECT_EQ(driver.stepAlignment(), 1U);
    EXPECT_EQ(driver.ratedVrefDutyPerMille(), Drv8426eDriver::RATED_VREF_DUTY_PER_MILLE);
}

TEST(Drv8426eDriver, MotorUsesSingleFullStepAlignmentAndDrv8426eVrefAndStepCap)
{
    // Arrange
    FakeDrv8426eHal hal;
    StubStepTimer timer;
    RecordingMotorCallback callback;
    Drv8426eDriver driver(hal, [](void *ctx) { static_cast<Motor *>(ctx)->onDriverFault(); }, nullptr);
    Motor motor(callback, driver, timer);
    ASSERT_EQ(motor.setPosition(0.0f), 0);

    // Act — request 0.00535 U (1 full step on 1:50, 6 full steps on 1:298).
    // Under 4-step DRV8428 alignment on 1:50 this would quantize to zero; DRV8426E accepts it.
    constexpr float singleFullStepUnits = 0.00535f;
    EXPECT_FALSE(motor.quantizesToZero(singleFullStepUnits));
    const int deliverErr = motor.deliver(singleFullStepUnits, 50U, 100U);

    // Assert — VREF uses DRV8426E 45.9% duty (4590 ns at 100% power)
    EXPECT_EQ(deliverErr, 0);
    EXPECT_EQ(hal.lastVrefPeriodNs, 10000U);
    EXPECT_EQ(hal.lastVrefPulseNs, 4590U);
    motor.stop();
    k_msleep(20);

    // Act — request runaway move beyond reservoir + margin step cap
    const int runawayErr = motor.deliver(1000.0f, 50U, 100U);

    // Assert
    EXPECT_EQ(runawayErr, -ERANGE);
}
