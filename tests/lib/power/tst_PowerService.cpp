#include "InsuBoxPowerDevice.h"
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
        BatteryStatus initialStatus{3850U, 60U, BatteryLevel::NORMAL, ChargeState::DISCHARGING, false, true};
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
                cb.onBatteryStatus(initialStatus);
            }
            return 0;
        }

        void deinit() override
        {
            deinitCalled = true;
            callback = nullptr;
        }

        void emitStatus(const BatteryStatus &status)
        {
            if (callback != nullptr)
            {
                callback->onBatteryStatus(status);
            }
        }
    };

    class RecordingPowerCallback final : public IPowerCallback
    {
    public:
        std::vector<BatteryStatus> statuses;

        void onBatteryStatus(const BatteryStatus &status) override
        {
            statuses.push_back(status);
        }
    };
} // namespace

TEST(InsuBoxPowerDeviceTest, EstimateSocPercentClampsAndInterpolatesLinearly)
{
    // Arrange & Act & Assert
    EXPECT_EQ(InsuBoxPowerDevice::estimateSocPercent(4300U), 100U);
    EXPECT_EQ(InsuBoxPowerDevice::estimateSocPercent(4200U), 100U);
    EXPECT_EQ(InsuBoxPowerDevice::estimateSocPercent(3750U), 45U);
    EXPECT_EQ(InsuBoxPowerDevice::estimateSocPercent(3450U), 10U);
    EXPECT_EQ(InsuBoxPowerDevice::estimateSocPercent(3000U), 0U);
    EXPECT_EQ(InsuBoxPowerDevice::estimateSocPercent(2500U), 0U);

    // Midpoint between 3900 mV (68%) and 3750 mV (45%) -> 56%
    EXPECT_EQ(InsuBoxPowerDevice::estimateSocPercent(3825U), 56U);
}

TEST(InsuBoxPowerDeviceTest, DecodeChargeStateMapsPgAndStatPins)
{
    // Arrange & Act & Assert
    EXPECT_EQ(InsuBoxPowerDevice::decodeChargeState(false, false), ChargeState::DISCHARGING);
    EXPECT_EQ(InsuBoxPowerDevice::decodeChargeState(true, true), ChargeState::CHARGING);
    EXPECT_EQ(InsuBoxPowerDevice::decodeChargeState(true, false), ChargeState::CHARGED);
    EXPECT_EQ(InsuBoxPowerDevice::decodeChargeState(false, true), ChargeState::FAULT);
}

TEST(InsuBoxPowerDeviceTest, RejectsSingleSampleMotorDroopAndAppliesHysteresis)
{
    // Arrange
    InsuBoxPowerDevice device(0U);

    // Act — two transient droop readings followed by recovery (debounceSamples == 3)
    EXPECT_EQ(device.evaluateNextLevel(3400U), BatteryLevel::NORMAL);
    EXPECT_EQ(device.evaluateNextLevel(3400U), BatteryLevel::NORMAL);
    EXPECT_EQ(device.evaluateNextLevel(3780U), BatteryLevel::NORMAL);

    // Act — 3 consecutive samples at 3450 mV -> LOW
    EXPECT_EQ(device.evaluateNextLevel(3450U), BatteryLevel::NORMAL);
    EXPECT_EQ(device.evaluateNextLevel(3450U), BatteryLevel::NORMAL);
    EXPECT_EQ(device.evaluateNextLevel(3450U), BatteryLevel::LOW);

    // Assert — hovering in deadband (3500 mV) stays LOW
    for (int sampleIdx = 0; sampleIdx < 4; ++sampleIdx)
    {
        EXPECT_EQ(device.evaluateNextLevel(3500U), BatteryLevel::LOW);
    }

    // Act — 3 consecutive samples at 3200 mV -> CRITICAL
    EXPECT_EQ(device.evaluateNextLevel(3200U), BatteryLevel::LOW);
    EXPECT_EQ(device.evaluateNextLevel(3200U), BatteryLevel::LOW);
    EXPECT_EQ(device.evaluateNextLevel(3200U), BatteryLevel::CRITICAL);

    // Act — recover to 3400 mV (>= 3350 criticalClear, < 3550 lowClear) -> LOW
    EXPECT_EQ(device.evaluateNextLevel(3400U), BatteryLevel::CRITICAL);
    EXPECT_EQ(device.evaluateNextLevel(3400U), BatteryLevel::CRITICAL);
    EXPECT_EQ(device.evaluateNextLevel(3400U), BatteryLevel::LOW);

    // Act — recover to 3600 mV (>= 3550 lowClear) -> NORMAL
    EXPECT_EQ(device.evaluateNextLevel(3600U), BatteryLevel::LOW);
    EXPECT_EQ(device.evaluateNextLevel(3600U), BatteryLevel::LOW);
    EXPECT_EQ(device.evaluateNextLevel(3600U), BatteryLevel::NORMAL);
}

TEST(PowerService, DispatchesAndCancelsBatteryAnnunciationsOnLevelTransitions)
{
    // Arrange
    EventDispatcher dispatcher;
    MockPowerDevice device;

    std::vector<PumpAnnunciationStatus> annunciations;
    dispatcher.subscribe<PumpAnnunciationStatus>(
        [&](const PumpAnnunciationStatus &event) { annunciations.push_back(event); });

    PowerService service(dispatcher, device);
    ASSERT_EQ(service.init(), 0);

    // Act — NORMAL -> LOW -> CRITICAL -> LOW -> NORMAL
    device.emitStatus({3450U, 10U, BatteryLevel::LOW, ChargeState::DISCHARGING, false, true});
    device.emitStatus({3200U, 2U, BatteryLevel::CRITICAL, ChargeState::DISCHARGING, false, true});
    device.emitStatus({3400U, 8U, BatteryLevel::LOW, ChargeState::CHARGING, true, true});
    device.emitStatus({3600U, 22U, BatteryLevel::NORMAL, ChargeState::CHARGING, true, true});

    // Assert
    ASSERT_EQ(annunciations.size(), 4U);
    EXPECT_EQ(annunciations[0].annunciation, AnnunciationType::BATTERY_LOW);
    EXPECT_FALSE(annunciations[0].cancel);
    EXPECT_EQ(annunciations[1].annunciation, AnnunciationType::BATTERY_EMPTY);
    EXPECT_FALSE(annunciations[1].cancel);
    EXPECT_EQ(annunciations[2].annunciation, AnnunciationType::BATTERY_EMPTY);
    EXPECT_TRUE(annunciations[2].cancel);
    EXPECT_EQ(annunciations[3].annunciation, AnnunciationType::BATTERY_LOW);
    EXPECT_TRUE(annunciations[3].cancel);
    EXPECT_EQ(service.getLastStatus().level, BatteryLevel::NORMAL);
}

TEST(PowerService, PublishesUsbInterlockOnBootAndAttachDetachUnlessDebugDisabled)
{
    // Arrange
    EventDispatcher dispatcher;
    MockPowerDevice device;
    device.initialStatus = {3900U, 68U, BatteryLevel::NORMAL, ChargeState::CHARGING, true, true};

    std::vector<bool> usbEvents;
    dispatcher.subscribe<UsbConnectionStateChanged>(
        [&](const UsbConnectionStateChanged &event) { usbEvents.push_back(event.connected); });

    PowerService service(dispatcher, device);

    // Act
    ASSERT_EQ(service.init(), 0);
    device.emitStatus({3900U, 68U, BatteryLevel::NORMAL, ChargeState::DISCHARGING, false, true});
    device.emitStatus({3900U, 68U, BatteryLevel::NORMAL, ChargeState::CHARGED, true, true});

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
    device.initialStatus = {0U, 0U, BatteryLevel::NORMAL, ChargeState::CHARGING, true, false};

    std::vector<PumpAnnunciationStatus> annunciations;
    dispatcher.subscribe<PumpAnnunciationStatus>(
        [&](const PumpAnnunciationStatus &event) { annunciations.push_back(event); });

    PowerService service(dispatcher, device);

    // Act
    ASSERT_EQ(service.init(), 0);

    // Assert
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

    // Act & Assert
    EXPECT_EQ(failingService.init(), -ENODEV);

    // Arrange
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
    ASSERT_EQ(callback.statuses.size(), 1U);
    EXPECT_TRUE(callback.statuses[0].batteryValid);
    EXPECT_EQ(callback.statuses[0].voltageMv, VirtualPowerDevice::DEFAULT_BATTERY_MV);
    EXPECT_EQ(callback.statuses[0].level, BatteryLevel::NORMAL);
    EXPECT_EQ(callback.statuses[0].chargeState, ChargeState::DISCHARGING);
    EXPECT_FALSE(callback.statuses[0].usbConnected);
}
