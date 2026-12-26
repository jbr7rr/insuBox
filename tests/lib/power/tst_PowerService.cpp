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
        bool emitOnInit = true;
        PowerSample initialSample{3850U, true, false, false, false};
        IPowerCallback *callback = nullptr;
        bool deinitCalled = false;

        int init(IPowerCallback &cb) override
        {
            callback = &cb;
            if (initResult != 0)
            {
                return initResult;
            }
            if (emitOnInit)
            {
                cb.onPowerSample(initialSample);
            }
            return 0;
        }

        void deinit() override
        {
            deinitCalled = true;
            callback = nullptr;
        }

        void emitSample(const PowerSample &sample)
        {
            if (callback != nullptr)
            {
                callback->onPowerSample(sample);
            }
        }
    };

    class RecordingPowerCallback final : public IPowerCallback
    {
    public:
        std::vector<PowerSample> samples;

        void onPowerSample(const PowerSample &sample) override
        {
            samples.push_back(sample);
        }
    };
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
    device.initialSample = {3800U, true, false, false, false};

    std::vector<PumpAnnunciationStatus> annunciations;
    dispatcher.subscribe<PumpAnnunciationStatus>(
        [&](const PumpAnnunciationStatus &event) { annunciations.push_back(event); });

    PowerService service(dispatcher, device);
    ASSERT_EQ(service.init(), 0);

    // Act — two transient droop readings followed by recovery (debounceSamples == 3)
    device.emitSample({3400U, true, false, false, false});
    device.emitSample({3400U, true, false, false, false});
    device.emitSample({3780U, true, false, false, false});

    // Assert — no LOW alarm raised
    EXPECT_EQ(service.getLastStatus().level, BatteryLevel::NORMAL);
    EXPECT_TRUE(annunciations.empty());
}

TEST(PowerService, TransitionsNormalLowCriticalAndRecoversWithHysteresis)
{
    // Arrange
    EventDispatcher dispatcher;
    MockPowerDevice device;
    device.initialSample = {3850U, true, false, false, false};

    std::vector<PumpAnnunciationStatus> annunciations;
    dispatcher.subscribe<PumpAnnunciationStatus>(
        [&](const PumpAnnunciationStatus &event) { annunciations.push_back(event); });

    PowerService service(dispatcher, device);
    ASSERT_EQ(service.init(), 0);

    // Act — 3 consecutive samples at 3450 mV -> LOW
    for (int sampleIdx = 0; sampleIdx < 3; ++sampleIdx)
    {
        device.emitSample({3450U, true, false, false, false});
    }

    // Assert — LOW raised; hovering in hysteresis deadband (3500 mV) stays LOW
    EXPECT_EQ(service.getLastStatus().level, BatteryLevel::LOW);
    ASSERT_EQ(annunciations.size(), 1U);
    EXPECT_EQ(annunciations[0].annunciation, AnnunciationType::BATTERY_LOW);
    EXPECT_FALSE(annunciations[0].cancel);

    for (int sampleIdx = 0; sampleIdx < 4; ++sampleIdx)
    {
        device.emitSample({3500U, true, false, false, false});
    }
    EXPECT_EQ(service.getLastStatus().level, BatteryLevel::LOW);

    // Act — 3 consecutive samples at 3200 mV -> CRITICAL
    for (int sampleIdx = 0; sampleIdx < 3; ++sampleIdx)
    {
        device.emitSample({3200U, true, false, false, false});
    }

    // Assert — BATTERY_EMPTY raised
    EXPECT_EQ(service.getLastStatus().level, BatteryLevel::CRITICAL);
    ASSERT_EQ(annunciations.size(), 2U);
    EXPECT_EQ(annunciations[1].annunciation, AnnunciationType::BATTERY_EMPTY);
    EXPECT_FALSE(annunciations[1].cancel);

    // Act — recover to 3400 mV (>= 3350 criticalClear, < 3550 lowClear) -> LOW
    for (int sampleIdx = 0; sampleIdx < 3; ++sampleIdx)
    {
        device.emitSample({3400U, true, false, false, false});
    }

    // Assert — BATTERY_EMPTY cancelled, level back to LOW
    EXPECT_EQ(service.getLastStatus().level, BatteryLevel::LOW);
    ASSERT_EQ(annunciations.size(), 3U);
    EXPECT_EQ(annunciations[2].annunciation, AnnunciationType::BATTERY_EMPTY);
    EXPECT_TRUE(annunciations[2].cancel);

    // Act — recover to 3600 mV (>= 3550 lowClear) -> NORMAL
    for (int sampleIdx = 0; sampleIdx < 3; ++sampleIdx)
    {
        device.emitSample({3600U, true, false, false, false});
    }

    // Assert — BATTERY_LOW cancelled, level NORMAL
    EXPECT_EQ(service.getLastStatus().level, BatteryLevel::NORMAL);
    ASSERT_EQ(annunciations.size(), 4U);
    EXPECT_EQ(annunciations[3].annunciation, AnnunciationType::BATTERY_LOW);
    EXPECT_TRUE(annunciations[3].cancel);
}

TEST(PowerService, PublishesUsbInterlockOnBootAndAttachDetachUnlessDebugDisabled)
{
    // Arrange
    EventDispatcher dispatcher;
    MockPowerDevice device;
    device.initialSample = {3900U, true, true, true, true}; // Boot plugged in

    std::vector<bool> usbEvents;
    dispatcher.subscribe<UsbConnectionStateChanged>(
        [&](const UsbConnectionStateChanged &event) { usbEvents.push_back(event.connected); });

    PowerService service(dispatcher, device);

    // Act
    ASSERT_EQ(service.init(), 0);
    device.emitSample({3900U, true, false, false, false});
    device.emitSample({3900U, true, true, false, true});

    // Assert
    EXPECT_EQ(service.getLastStatus().chargeState, ChargeState::CHARGED);
    EXPECT_TRUE(service.getLastStatus().usbConnected);
#ifdef CONFIG_IB_DEBUG_DISABLE_USB_INTERLOCK
    EXPECT_TRUE(usbEvents.empty());
#else
    ASSERT_EQ(usbEvents.size(), 3U);
    EXPECT_TRUE(usbEvents[0]);
    EXPECT_FALSE(usbEvents[1]);
    EXPECT_TRUE(usbEvents[2]);
#endif
}

TEST(PowerService, HandlesInvalidBatteryReadingWhileStillTrackingUsbAndCharger)
{
    // Arrange — e.g. v0.2 board without BAT_MEAS ADC channel
    EventDispatcher dispatcher;
    MockPowerDevice device;
    device.initialSample = {0U, false, true, true, true};

    std::vector<PumpAnnunciationStatus> annunciations;
    dispatcher.subscribe<PumpAnnunciationStatus>(
        [&](const PumpAnnunciationStatus &event) { annunciations.push_back(event); });

    PowerService service(dispatcher, device);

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

TEST(PowerService, PropagatesDeviceInitFailureAndDeinitializesOnDestroy)
{
    // Arrange
    EventDispatcher dispatcher;
    MockPowerDevice failingDevice;
    failingDevice.initResult = -ENODEV;
    PowerService failingService(dispatcher, failingDevice);

    // Act & Assert — init failure propagates
    EXPECT_EQ(failingService.init(), -ENODEV);

    // Arrange — healthy device deinitializes on service destruction
    MockPowerDevice healthyDevice;
    {
        PowerService healthyService(dispatcher, healthyDevice);
        ASSERT_EQ(healthyService.init(), 0);
    }

    // Assert
    EXPECT_TRUE(healthyDevice.deinitCalled);
}

TEST(PowerService, VirtualPowerDeviceEmitsNominalUnpluggedBatteryOnInit)
{
    // Arrange
    VirtualPowerDevice virtualDevice;
    RecordingPowerCallback callback;

    // Act
    ASSERT_EQ(virtualDevice.init(callback), 0);

    // Assert
    ASSERT_EQ(callback.samples.size(), 1U);
    EXPECT_TRUE(callback.samples[0].batteryValid);
    EXPECT_EQ(callback.samples[0].batteryMv, VirtualPowerDevice::DEFAULT_BATTERY_MV);
    EXPECT_FALSE(callback.samples[0].powerGood);
    EXPECT_FALSE(callback.samples[0].charging);
    EXPECT_FALSE(callback.samples[0].usbConnected);
}
