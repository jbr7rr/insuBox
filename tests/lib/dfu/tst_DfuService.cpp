#include <dfu/DfuService.h>

#include "DfuTransport.h"

#include <cerrno>
#include <gtest/gtest.h>
#include <vector>
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/fff.h>

DEFINE_FFF_GLOBALS;

extern "C" {
DECLARE_FAKE_VALUE_FUNC(int, ib_dfu_transport_enable);
DECLARE_FAKE_VALUE_FUNC(int, ib_dfu_transport_disable);
DEFINE_FAKE_VALUE_FUNC(int, ib_dfu_transport_enable);
DEFINE_FAKE_VALUE_FUNC(int, ib_dfu_transport_disable);
DEFINE_FAKE_VALUE_FUNC(bool, boot_is_img_confirmed);
DEFINE_FAKE_VALUE_FUNC(int, boot_write_img_confirmed);
}

namespace
{
    EventDispatcher *gActiveDispatcherForFake = nullptr;

#ifndef CONFIG_IB_DEBUG_USB_DFU_AUTO
    int unplugDuringEnableFake()
    {
        if (gActiveDispatcherForFake != nullptr)
        {
            gActiveDispatcherForFake->dispatch<UsbConnectionStateChanged>({false});
        }
        return 0;
    }
#endif

    class DfuServiceTest : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            RESET_FAKE(ib_dfu_transport_enable);
            RESET_FAKE(ib_dfu_transport_disable);
            RESET_FAKE(boot_is_img_confirmed);
            RESET_FAKE(boot_write_img_confirmed);
            FFF_RESET_HISTORY();

            ib_dfu_transport_enable_fake.return_val = 0;
            ib_dfu_transport_disable_fake.return_val = 0;
            boot_is_img_confirmed_fake.return_val = false;
            boot_write_img_confirmed_fake.return_val = 0;
            gActiveDispatcherForFake = nullptr;

            mEvents.clear();
            mStateRequests = 0U;
            ASSERT_TRUE(mDispatcher.subscribe<UpdateModeStatusEvent>(
                [this](const UpdateModeStatusEvent &evt) { mEvents.push_back(evt); }));
            ASSERT_TRUE(
                mDispatcher.subscribe<RequestPumpState>([this](const RequestPumpState &) { ++mStateRequests; }));
        }

        void publishSafeIdleWithUsb()
        {
            PumpTherapySnapshot snapshot{};
            snapshot.activeMode = PumpActiveMode::IDLE;
            snapshot.usbConnected = true;
            mDispatcher.dispatch<PumpTherapySnapshot>(snapshot);
        }

        EventDispatcher mDispatcher;
        std::vector<UpdateModeStatusEvent> mEvents;
        size_t mStateRequests{0U};
    };

#ifndef CONFIG_IB_DEBUG_USB_DFU_AUTO
    TEST_F(DfuServiceTest, InitKeepsUpdateModeDisabledAndRequestsPumpState)
    {
        // Arrange
        DfuService service(mDispatcher);

        // Act
        const int rc = service.init();

        // Assert
        EXPECT_EQ(rc, 0);
        EXPECT_EQ(mStateRequests, 1U);
        EXPECT_FALSE(service.isUpdateModeActive());
        EXPECT_EQ(ib_dfu_transport_enable_fake.call_count, 0U);
        EXPECT_TRUE(mEvents.empty());
    }

    TEST_F(DfuServiceTest, InitIsIdempotent)
    {
        // Arrange
        DfuService service(mDispatcher);
        ASSERT_EQ(service.init(), 0);

        // Act
        const int rc = service.init();

        // Assert
        EXPECT_EQ(rc, 0);
        EXPECT_EQ(mStateRequests, 1U);
        EXPECT_FALSE(service.isUpdateModeActive());
    }

    TEST_F(DfuServiceTest, EnterUpdateModeRejectedWhenPumpStateUnknown)
    {
        // Arrange
        DfuService service(mDispatcher);
        ASSERT_EQ(service.init(), 0);

        // Act
        const int rc = service.enterUpdateMode();

        // Assert
        EXPECT_EQ(rc, -EBUSY);
        EXPECT_FALSE(service.isUpdateModeActive());
        EXPECT_EQ(ib_dfu_transport_enable_fake.call_count, 0U);
        ASSERT_EQ(mEvents.size(), 1U);
        EXPECT_FALSE(mEvents[0].active);
        EXPECT_TRUE(mEvents[0].rejected);
    }

    TEST_F(DfuServiceTest, EnterUpdateModeRejectedWhenUsbDisconnected)
    {
        // Arrange
        DfuService service(mDispatcher);
        ASSERT_EQ(service.init(), 0);

        PumpTherapySnapshot snapshot{};
        snapshot.activeMode = PumpActiveMode::IDLE;
        snapshot.usbConnected = false;
        mDispatcher.dispatch<PumpTherapySnapshot>(snapshot);

        // Act
        const int rc = service.enterUpdateMode();

        // Assert
        EXPECT_EQ(rc, -EBUSY);
        EXPECT_FALSE(service.isUpdateModeActive());
        EXPECT_EQ(ib_dfu_transport_enable_fake.call_count, 0U);
    }

    TEST_F(DfuServiceTest, EnterUpdateModeAllowedAfterUsbAttachEvent)
    {
        // Arrange
        DfuService service(mDispatcher);
        ASSERT_EQ(service.init(), 0);

        PumpTherapySnapshot snapshot{};
        snapshot.activeMode = PumpActiveMode::IDLE;
        snapshot.usbConnected = false;
        mDispatcher.dispatch<PumpTherapySnapshot>(snapshot);
        mDispatcher.dispatch<UsbConnectionStateChanged>({true});

        // Act
        const int rc = service.enterUpdateMode();

        // Assert
        EXPECT_EQ(rc, 0);
        EXPECT_TRUE(service.isUpdateModeActive());
        EXPECT_EQ(ib_dfu_transport_enable_fake.call_count, 1U);
    }

    TEST_F(DfuServiceTest, EnterUpdateModeRequestEnablesTransportAndPublishesStatus)
    {
        // Arrange
        DfuService service(mDispatcher);
        ASSERT_EQ(service.init(), 0);
        publishSafeIdleWithUsb();

        // Act
        mDispatcher.dispatch<EnterUpdateModeRequest>({});

        // Assert
        EXPECT_TRUE(service.isUpdateModeActive());
        EXPECT_EQ(ib_dfu_transport_enable_fake.call_count, 1U);
        ASSERT_EQ(mEvents.size(), 1U);
        EXPECT_TRUE(mEvents[0].active);
        EXPECT_FALSE(mEvents[0].rejected);
    }

    TEST_F(DfuServiceTest, EnterUpdateModeIsIdempotentOnceActive)
    {
        // Arrange
        DfuService service(mDispatcher);
        ASSERT_EQ(service.init(), 0);
        publishSafeIdleWithUsb();
        ASSERT_EQ(service.enterUpdateMode(), 0);

        // Act
        const int rc = service.enterUpdateMode();

        // Assert
        EXPECT_EQ(rc, 0);
        EXPECT_EQ(ib_dfu_transport_enable_fake.call_count, 1U);
        EXPECT_EQ(mEvents.size(), 1U);
    }

    TEST_F(DfuServiceTest, EnterUpdateModeRejectedWhileBolusInProgressEvenWhenOperationalStateReady)
    {
        // Arrange
        DfuService service(mDispatcher);
        ASSERT_EQ(service.init(), 0);
        publishSafeIdleWithUsb();

        PumpTherapySnapshot delivering{};
        delivering.activeMode = PumpActiveMode::DELIVERING_BOLUS;
        delivering.operationalState = OperationalState::READY;
        delivering.usbConnected = true;
        mDispatcher.dispatch<PumpTherapySnapshot>(delivering);

        // Act
        const int rc = service.enterUpdateMode();

        // Assert
        EXPECT_EQ(rc, -EBUSY);
        EXPECT_FALSE(service.isUpdateModeActive());
        EXPECT_EQ(ib_dfu_transport_enable_fake.call_count, 0U);
        ASSERT_EQ(mEvents.size(), 1U);
        EXPECT_FALSE(mEvents[0].active);
        EXPECT_TRUE(mEvents[0].rejected);
    }

    TEST_F(DfuServiceTest, EnterUpdateModeAllowedAfterBolusCompletes)
    {
        // Arrange
        DfuService service(mDispatcher);
        ASSERT_EQ(service.init(), 0);
        publishSafeIdleWithUsb();

        PumpTherapySnapshot delivering{};
        delivering.activeMode = PumpActiveMode::DELIVERING_BOLUS;
        delivering.usbConnected = true;
        mDispatcher.dispatch<PumpTherapySnapshot>(delivering);

        publishSafeIdleWithUsb();

        // Act
        const int rc = service.enterUpdateMode();

        // Assert
        EXPECT_EQ(rc, 0);
        EXPECT_TRUE(service.isUpdateModeActive());
    }

    TEST_F(DfuServiceTest, EnterUpdateModeRejectedDuringPrimingOrPreparingAndAllowedWhenReady)
    {
        // Arrange
        DfuService service(mDispatcher);
        ASSERT_EQ(service.init(), 0);
        publishSafeIdleWithUsb();

        PumpTherapySnapshot priming{};
        priming.activeMode = PumpActiveMode::IDLE;
        priming.operationalState = OperationalState::PRIMING;
        priming.usbConnected = true;
        mDispatcher.dispatch<PumpTherapySnapshot>(priming);

        // Act & Assert (rejected while priming)
        EXPECT_EQ(service.enterUpdateMode(), -EBUSY);
        EXPECT_FALSE(service.isUpdateModeActive());

        // Arrange (preparing/retracting)
        PumpTherapySnapshot preparing{};
        preparing.activeMode = PumpActiveMode::IDLE;
        preparing.operationalState = OperationalState::PREPARING;
        preparing.usbConnected = true;
        mDispatcher.dispatch<PumpTherapySnapshot>(preparing);

        // Act & Assert (rejected while preparing)
        EXPECT_EQ(service.enterUpdateMode(), -EBUSY);
        EXPECT_FALSE(service.isUpdateModeActive());

        // Arrange (ready)
        PumpTherapySnapshot ready{};
        ready.activeMode = PumpActiveMode::IDLE;
        ready.operationalState = OperationalState::READY;
        ready.usbConnected = true;
        mDispatcher.dispatch<PumpTherapySnapshot>(ready);

        // Act & Assert (allowed when ready)
        EXPECT_EQ(service.enterUpdateMode(), 0);
        EXPECT_TRUE(service.isUpdateModeActive());
    }

    TEST_F(DfuServiceTest, EnterUpdateModeTracksTherapySnapshotActiveMode)
    {
        // Arrange
        DfuService service(mDispatcher);
        ASSERT_EQ(service.init(), 0);

        PumpTherapySnapshot active{};
        active.activeMode = PumpActiveMode::DELIVERING_BOLUS;
        active.usbConnected = true;
        mDispatcher.dispatch<PumpTherapySnapshot>(active);

        // Act & Assert (rejected while active)
        EXPECT_EQ(service.enterUpdateMode(), -EBUSY);

        // Arrange (fault lockout still permits firmware update when USB connected)
        PumpTherapySnapshot faultLockout{};
        faultLockout.activeMode = PumpActiveMode::FAULT_LOCKOUT;
        faultLockout.usbConnected = true;
        mDispatcher.dispatch<PumpTherapySnapshot>(faultLockout);

        // Act & Assert (allowed in fault lockout)
        EXPECT_EQ(service.enterUpdateMode(), 0);
        EXPECT_TRUE(service.isUpdateModeActive());
    }

    TEST_F(DfuServiceTest, EnterUpdateModePropagatesTransportError)
    {
        // Arrange
        DfuService service(mDispatcher);
        ASSERT_EQ(service.init(), 0);
        publishSafeIdleWithUsb();
        ib_dfu_transport_enable_fake.return_val = -EIO;

        // Act
        const int rc = service.enterUpdateMode();

        // Assert
        EXPECT_EQ(rc, -EIO);
        EXPECT_FALSE(service.isUpdateModeActive());
        ASSERT_EQ(mEvents.size(), 1U);
        EXPECT_FALSE(mEvents[0].active);
        EXPECT_TRUE(mEvents[0].rejected);
    }

    TEST_F(DfuServiceTest, UsbDisconnectEndsUpdateModeAndDisablesTransport)
    {
        // Arrange
        DfuService service(mDispatcher);
        ASSERT_EQ(service.init(), 0);
        publishSafeIdleWithUsb();
        ASSERT_EQ(service.enterUpdateMode(), 0);
        ASSERT_TRUE(service.isUpdateModeActive());

        // Act
        mDispatcher.dispatch<UsbConnectionStateChanged>({false});

        // Assert
        EXPECT_FALSE(service.isUpdateModeActive());
        EXPECT_EQ(ib_dfu_transport_disable_fake.call_count, 1U);
        ASSERT_EQ(mEvents.size(), 2U);
        EXPECT_FALSE(mEvents[1].active);
        EXPECT_FALSE(mEvents[1].rejected);
        EXPECT_EQ(service.enterUpdateMode(), -EBUSY);
    }

    TEST_F(DfuServiceTest, ActivePumpMotionEndsUpdateModeAndDisablesTransport)
    {
        // Arrange
        DfuService service(mDispatcher);
        ASSERT_EQ(service.init(), 0);
        publishSafeIdleWithUsb();
        ASSERT_EQ(service.enterUpdateMode(), 0);

        // Act
        PumpTherapySnapshot retracting{};
        retracting.activeMode = PumpActiveMode::RETRACTING;
        retracting.usbConnected = true;
        mDispatcher.dispatch<PumpTherapySnapshot>(retracting);

        // Assert
        EXPECT_FALSE(service.isUpdateModeActive());
        EXPECT_EQ(ib_dfu_transport_disable_fake.call_count, 1U);
    }

    TEST_F(DfuServiceTest, UnplugDuringTransportEnableImmediatelyDisablesAndRejects)
    {
        // Arrange
        DfuService service(mDispatcher);
        ASSERT_EQ(service.init(), 0);
        publishSafeIdleWithUsb();
        gActiveDispatcherForFake = &mDispatcher;
        ib_dfu_transport_enable_fake.custom_fake = unplugDuringEnableFake;

        // Act
        const int rc = service.enterUpdateMode();

        // Assert
        EXPECT_EQ(rc, -EBUSY);
        EXPECT_FALSE(service.isUpdateModeActive());
        EXPECT_EQ(ib_dfu_transport_enable_fake.call_count, 1U);
        EXPECT_EQ(ib_dfu_transport_disable_fake.call_count, 1U);
        ASSERT_EQ(mEvents.size(), 1U);
        EXPECT_FALSE(mEvents[0].active);
        EXPECT_TRUE(mEvents[0].rejected);
    }

    TEST_F(DfuServiceTest, RetractRequestSynchronouslyDisablesTransport)
    {
        // Arrange
        DfuService service(mDispatcher);
        ASSERT_EQ(service.init(), 0);
        publishSafeIdleWithUsb();
        ASSERT_EQ(service.enterUpdateMode(), 0);
        ASSERT_TRUE(service.isUpdateModeActive());

        // Act
        mDispatcher.dispatch<RetractRequest>({});

        // Assert
        EXPECT_FALSE(service.isUpdateModeActive());
        EXPECT_EQ(ib_dfu_transport_disable_fake.call_count, 1U);
        ASSERT_EQ(mEvents.size(), 2U);
        EXPECT_FALSE(mEvents[1].active);
        EXPECT_FALSE(mEvents[1].rejected);
    }

    TEST_F(DfuServiceTest, DisableFailureKeepsActiveStateReportsErrorAndRetries)
    {
        // Arrange
        DfuService service(mDispatcher);
        ASSERT_EQ(service.init(), 0);
        publishSafeIdleWithUsb();
        ASSERT_EQ(service.enterUpdateMode(), 0);
        ib_dfu_transport_disable_fake.return_val = -EIO;

        // Act (disconnect fails to disable transport)
        mDispatcher.dispatch<UsbConnectionStateChanged>({false});

        // Assert (remains active, reports error status)
        EXPECT_TRUE(service.isUpdateModeActive());
        EXPECT_EQ(ib_dfu_transport_disable_fake.call_count, 1U);
        ASSERT_EQ(mEvents.size(), 2U);
        EXPECT_TRUE(mEvents[1].active);
        EXPECT_TRUE(mEvents[1].rejected);

        // Act (subsequent exit event retries and succeeds)
        ib_dfu_transport_disable_fake.return_val = 0;
        mDispatcher.dispatch<UsbConnectionStateChanged>({false});

        // Assert
        EXPECT_FALSE(service.isUpdateModeActive());
        EXPECT_EQ(ib_dfu_transport_disable_fake.call_count, 2U);
        ASSERT_EQ(mEvents.size(), 3U);
        EXPECT_FALSE(mEvents[2].active);
        EXPECT_FALSE(mEvents[2].rejected);
    }

    TEST_F(DfuServiceTest, UnplugDuringEnableWithDisableFailureKeepsActiveAndReturnsError)
    {
        // Arrange
        DfuService service(mDispatcher);
        ASSERT_EQ(service.init(), 0);
        publishSafeIdleWithUsb();
        gActiveDispatcherForFake = &mDispatcher;
        ib_dfu_transport_enable_fake.custom_fake = unplugDuringEnableFake;
        ib_dfu_transport_disable_fake.return_val = -EIO;

        // Act
        const int rc = service.enterUpdateMode();

        // Assert
        EXPECT_EQ(rc, -EIO);
        EXPECT_TRUE(service.isUpdateModeActive());
        EXPECT_EQ(ib_dfu_transport_disable_fake.call_count, 1U);
        ASSERT_EQ(mEvents.size(), 1U);
        EXPECT_TRUE(mEvents[0].active);
        EXPECT_TRUE(mEvents[0].rejected);
    }

    TEST_F(DfuServiceTest, InitFailsWhenDispatcherListenerSlotsAreFull)
    {
        // Arrange
        for (size_t i = 0U; i < EventDispatcher::MAX_LISTENERS_PER_EVENT; ++i)
        {
            ASSERT_TRUE(mDispatcher.subscribe<EnterUpdateModeRequest>([](const EnterUpdateModeRequest &) {}));
        }
        DfuService service(mDispatcher);

        // Act
        const int rc = service.init();

        // Assert
        EXPECT_EQ(rc, -ENOMEM);
    }
#else
    TEST_F(DfuServiceTest, DebugAutoDfuEnablesTransportOnInit)
    {
        // Arrange
        DfuService service(mDispatcher);

        // Act
        const int rc = service.init();

        // Assert
        EXPECT_EQ(rc, 0);
        EXPECT_TRUE(service.isUpdateModeActive());
        EXPECT_EQ(ib_dfu_transport_enable_fake.call_count, 1U);
        ASSERT_EQ(mEvents.size(), 1U);
        EXPECT_TRUE(mEvents[0].active);
        EXPECT_FALSE(mEvents[0].rejected);
    }
#endif

    TEST_F(DfuServiceTest, ConfirmBootImageWithholdsConfirmationWhenSystemUnhealthy)
    {
        // Arrange
        DfuService service(mDispatcher);
        boot_is_img_confirmed_fake.return_val = false;

        // Act
        const int rc = service.confirmBootImage(false);

        // Assert
        EXPECT_EQ(rc, -EPERM);
        EXPECT_EQ(boot_is_img_confirmed_fake.call_count, 0U);
        EXPECT_EQ(boot_write_img_confirmed_fake.call_count, 0U);
    }

    TEST_F(DfuServiceTest, ConfirmBootImageWritesConfirmationWhenHealthyAndUnconfirmed)
    {
        // Arrange
        DfuService service(mDispatcher);
        boot_is_img_confirmed_fake.return_val = false;
        boot_write_img_confirmed_fake.return_val = 0;

        // Act
        const int rc = service.confirmBootImage(true);

        // Assert
        EXPECT_EQ(rc, 0);
        EXPECT_EQ(boot_is_img_confirmed_fake.call_count, 1U);
        EXPECT_EQ(boot_write_img_confirmed_fake.call_count, 1U);
    }

    TEST_F(DfuServiceTest, ConfirmBootImageSkipsWriteWhenAlreadyConfirmed)
    {
        // Arrange
        DfuService service(mDispatcher);
        boot_is_img_confirmed_fake.return_val = true;

        // Act
        const int rc = service.confirmBootImage(true);

        // Assert
        EXPECT_EQ(rc, 0);
        EXPECT_EQ(boot_is_img_confirmed_fake.call_count, 1U);
        EXPECT_EQ(boot_write_img_confirmed_fake.call_count, 0U);
    }

    TEST_F(DfuServiceTest, ConfirmBootImagePropagatesFailure)
    {
        // Arrange
        DfuService service(mDispatcher);
        boot_is_img_confirmed_fake.return_val = false;
        boot_write_img_confirmed_fake.return_val = -EIO;

        // Act
        const int rc = service.confirmBootImage(true);

        // Assert
        EXPECT_EQ(rc, -EIO);
        EXPECT_EQ(boot_write_img_confirmed_fake.call_count, 1U);
    }
} // namespace
