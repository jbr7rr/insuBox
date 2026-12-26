#include <events/EventDispatcher.h>
#include <power/IPowerDevice.h>
#include <power/PowerService.h>
#include <power/VirtualPowerDevice.h>
#include <pump/PumpServiceMessages.h>

#include <errno.h>
#include <gtest/gtest.h>

#include <vector>

namespace
{
    class MockPowerDevice final : public IPowerDevice
    {
    public:
        int initResult = 0;
        int readResult = 0;
        PowerSample nextSample{};
        StateChangeCallback cb = nullptr;
        void *cbCtx = nullptr;
        bool deinitCalled = false;

        int init(StateChangeCallback onStateChange, void *ctx) override
        {
            cb = onStateChange;
            cbCtx = ctx;
            return initResult;
        }

        void deinit() override
        {
            deinitCalled = true;
        }

        int readSample(PowerSample &sample) override
        {
            if (readResult != 0)
            {
                return readResult;
            }
            sample = nextSample;
            return 0;
        }

        void triggerStateChange()
        {
            if (cb != nullptr)
            {
                cb(cbCtx);
            }
        }
    };

    PowerThresholds manualPollThresholds()
    {
        PowerThresholds thresholds{};
        thresholds.pollIntervalMs = 0U;
        return thresholds;
    }
} // namespace

TEST(PowerService, EstimateSocPercentClampsAndInterpolatesLinearly)
{
    // Arrange & Act & Assert
    EXPECT_EQ(PowerService::estimateSocPercent(4300U), 100U);
    EXPECT_EQ(PowerService::estimateSocPercent(4200U), 100U);
    EXPECT_EQ(PowerService::estimateSocPercent(3750U), 45U);
    EXPECT_EQ(PowerService::estimateSocPercent(3450U), 10U);
    EXPECT_EQ(PowerService::estimateSocPercent(3000U), 0U);
    EXPECT_EQ(PowerService::estimateSocPercent(2500U), 0U);

    // Midpoint between 3900 mV (68%) and 3750 mV (45%) -> 56%
    EXPECT_EQ(PowerService::estimateSocPercent(3825U), 56U);
}

TEST(PowerService, DecodeChargeStateMapsPgAndStatPins)
{
    // Arrange & Act & Assert
    EXPECT_EQ(PowerService::decodeChargeState(false, false), ChargeState::DISCHARGING);
    EXPECT_EQ(PowerService::decodeChargeState(true, true), ChargeState::CHARGING);
    EXPECT_EQ(PowerService::decodeChargeState(true, false), ChargeState::CHARGED);
    EXPECT_EQ(PowerService::decodeChargeState(false, true), ChargeState::FAULT);
}

TEST(PowerService, RejectsSingleSampleMotorDroopAndRequiresConsecutiveSamples)
{
    // Arrange
    EventDispatcher dispatcher;
    MockPowerDevice device;
    device.nextSample = {3800U, true, false, false, false};

    std::vector<PumpAnnunciationStatus> annunciations;
    dispatcher.subscribe<PumpAnnunciationStatus>(
        [&](const PumpAnnunciationStatus &event) { annunciations.push_back(event); });

    PowerService service(dispatcher, device, manualPollThresholds());
    ASSERT_EQ(service.init(), 0);

    // Act — two transient droop readings followed by recovery (debounceSamples == 3)
    device.nextSample.batteryMv = 3400U;
    ASSERT_EQ(service.pollOnce(), 0);
    ASSERT_EQ(service.pollOnce(), 0);
    device.nextSample.batteryMv = 3780U;
    ASSERT_EQ(service.pollOnce(), 0);

    // Assert — no LOW alarm raised
    EXPECT_EQ(service.getLastStatus().level, BatteryLevel::NORMAL);
    EXPECT_TRUE(annunciations.empty());
}

TEST(PowerService, TransitionsNormalLowCriticalAndRecoversWithHysteresis)
{
    // Arrange
    EventDispatcher dispatcher;
    MockPowerDevice device;
    device.nextSample = {3850U, true, false, false, false};

    std::vector<PumpAnnunciationStatus> annunciations;
    dispatcher.subscribe<PumpAnnunciationStatus>(
        [&](const PumpAnnunciationStatus &event) { annunciations.push_back(event); });

    PowerService service(dispatcher, device, manualPollThresholds());
    ASSERT_EQ(service.init(), 0);

    // Act — 3 consecutive samples at 3450 mV -> LOW
    device.nextSample.batteryMv = 3450U;
    for (int sampleIdx = 0; sampleIdx < 3; ++sampleIdx)
    {
        ASSERT_EQ(service.pollOnce(), 0);
    }

    // Assert — LOW raised; hovering in hysteresis deadband (3500 mV) stays LOW
    EXPECT_EQ(service.getLastStatus().level, BatteryLevel::LOW);
    ASSERT_EQ(annunciations.size(), 1U);
    EXPECT_EQ(annunciations[0].annunciation, AnnunciationType::BATTERY_LOW);
    EXPECT_FALSE(annunciations[0].cancel);

    device.nextSample.batteryMv = 3500U;
    for (int sampleIdx = 0; sampleIdx < 4; ++sampleIdx)
    {
        ASSERT_EQ(service.pollOnce(), 0);
    }
    EXPECT_EQ(service.getLastStatus().level, BatteryLevel::LOW);

    // Act — 3 consecutive samples at 3200 mV -> CRITICAL
    device.nextSample.batteryMv = 3200U;
    for (int sampleIdx = 0; sampleIdx < 3; ++sampleIdx)
    {
        ASSERT_EQ(service.pollOnce(), 0);
    }

    // Assert — BATTERY_EMPTY raised
    EXPECT_EQ(service.getLastStatus().level, BatteryLevel::CRITICAL);
    ASSERT_EQ(annunciations.size(), 2U);
    EXPECT_EQ(annunciations[1].annunciation, AnnunciationType::BATTERY_EMPTY);
    EXPECT_FALSE(annunciations[1].cancel);

    // Act — recover to 3400 mV (>= 3350 criticalClear, < 3550 lowClear) -> LOW
    device.nextSample.batteryMv = 3400U;
    for (int sampleIdx = 0; sampleIdx < 3; ++sampleIdx)
    {
        ASSERT_EQ(service.pollOnce(), 0);
    }

    // Assert — BATTERY_EMPTY cancelled, level back to LOW
    EXPECT_EQ(service.getLastStatus().level, BatteryLevel::LOW);
    ASSERT_EQ(annunciations.size(), 3U);
    EXPECT_EQ(annunciations[2].annunciation, AnnunciationType::BATTERY_EMPTY);
    EXPECT_TRUE(annunciations[2].cancel);

    // Act — recover to 3600 mV (>= 3550 lowClear) -> NORMAL
    device.nextSample.batteryMv = 3600U;
    for (int sampleIdx = 0; sampleIdx < 3; ++sampleIdx)
    {
        ASSERT_EQ(service.pollOnce(), 0);
    }

    // Assert — BATTERY_LOW cancelled, level NORMAL
    EXPECT_EQ(service.getLastStatus().level, BatteryLevel::NORMAL);
    ASSERT_EQ(annunciations.size(), 4U);
    EXPECT_EQ(annunciations[3].annunciation, AnnunciationType::BATTERY_LOW);
    EXPECT_TRUE(annunciations[3].cancel);
}

TEST(PowerService, PublishesUsbInterlockOnBootAndAttachDetach)
{
    // Arrange
    EventDispatcher dispatcher;
    MockPowerDevice device;
    device.nextSample = {3900U, true, true, true, true}; // Boot plugged in

    std::vector<bool> usbEvents;
    dispatcher.subscribe<UsbConnectionStateChanged>(
        [&](const UsbConnectionStateChanged &event) { usbEvents.push_back(event.connected); });

    PowerService service(dispatcher, device, manualPollThresholds());

    // Act
    ASSERT_EQ(service.init(), 0);
    device.nextSample = {3900U, true, false, false, false};
    ASSERT_EQ(service.pollOnce(), 0);
    device.nextSample = {3900U, true, true, false, true};
    ASSERT_EQ(service.pollOnce(), 0);

    // Assert
    ASSERT_EQ(usbEvents.size(), 3U);
    EXPECT_TRUE(usbEvents[0]);
    EXPECT_FALSE(usbEvents[1]);
    EXPECT_TRUE(usbEvents[2]);
    EXPECT_EQ(service.getLastStatus().chargeState, ChargeState::CHARGED);
}

TEST(PowerService, HandlesInvalidBatteryReadingWhileStillTrackingUsbAndCharger)
{
    // Arrange — e.g. v0.2 board without BAT_MEAS ADC channel
    EventDispatcher dispatcher;
    MockPowerDevice device;
    device.nextSample = {0U, false, true, true, true};

    std::vector<PumpAnnunciationStatus> annunciations;
    dispatcher.subscribe<PumpAnnunciationStatus>(
        [&](const PumpAnnunciationStatus &event) { annunciations.push_back(event); });

    PowerService service(dispatcher, device, manualPollThresholds());

    // Act
    ASSERT_EQ(service.init(), 0);

    // Assert — no false battery-low alarm despite 0 mV when batteryValid is false
    const BatteryStatus status = service.getLastStatus();
    EXPECT_FALSE(status.batteryValid);
    EXPECT_EQ(status.level, BatteryLevel::NORMAL);
    EXPECT_EQ(status.chargeState, ChargeState::CHARGING);
    EXPECT_TRUE(status.usbConnected);
    EXPECT_TRUE(annunciations.empty());
}

TEST(PowerService, HandlesReadErrorWithoutCorruptingLastKnownStatus)
{
    // Arrange
    EventDispatcher dispatcher;
    MockPowerDevice device;
    device.nextSample = {3900U, true, false, false, false};
    PowerService service(dispatcher, device, manualPollThresholds());
    ASSERT_EQ(service.init(), 0);

    // Act
    device.readResult = -EIO;
    const int err = service.pollOnce();

    // Assert
    EXPECT_EQ(err, -EIO);
    EXPECT_EQ(service.getLastStatus().voltageMv, 3900U);
    EXPECT_EQ(service.getLastStatus().level, BatteryLevel::NORMAL);
}

TEST(PowerService, StateChangeIrqSchedulesDeferredPoll)
{
    // Arrange
    EventDispatcher dispatcher;
    MockPowerDevice device;
    device.nextSample = {3850U, true, false, false, false};

    std::vector<bool> usbEvents;
    dispatcher.subscribe<UsbConnectionStateChanged>(
        [&](const UsbConnectionStateChanged &event) { usbEvents.push_back(event.connected); });

    PowerService service(dispatcher, device, manualPollThresholds());
    ASSERT_EQ(service.init(), 0);

    // Act — simulate CHRG_PG edge interrupt
    device.nextSample = {3850U, true, true, true, true};
    device.triggerStateChange();
    k_msleep(100);

    // Assert
    ASSERT_EQ(usbEvents.size(), 1U);
    EXPECT_TRUE(usbEvents[0]);
}

TEST(PowerService, VirtualPowerDeviceReportsNominalUnpluggedBattery)
{
    // Arrange
    VirtualPowerDevice virtualDevice;
    PowerSample sample{};

    // Act
    ASSERT_EQ(virtualDevice.init(nullptr, nullptr), 0);
    ASSERT_EQ(virtualDevice.readSample(sample), 0);

    // Assert
    EXPECT_TRUE(sample.batteryValid);
    EXPECT_EQ(sample.batteryMv, VirtualPowerDevice::DEFAULT_BATTERY_MV);
    EXPECT_FALSE(sample.powerGood);
    EXPECT_FALSE(sample.charging);
    EXPECT_FALSE(sample.usbConnected);
}
