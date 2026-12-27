#include <gtest/gtest.h>
#include <hmi/HmiService.h>

#include "mocks/MockHmiDevice.h"

using namespace ::testing;

class HmiServiceTest : public ::testing::Test
{
protected:
    EventDispatcher mEventDispatcher;
    NiceMock<MockHmiDevice> mMockHmiDevice;
    HmiService mHmiService;

    HmiServiceTest() : mHmiService(mEventDispatcher, mMockHmiDevice) {}

    ~HmiServiceTest() override = default;
};

TEST_F(HmiServiceTest, init_Should_CallHmiDeviceInitAndRequestSnapshots)
{
    // Arrange
    int pumpStateRequests = 0;
    int powerStateRequests = 0;
    EXPECT_TRUE(mEventDispatcher.subscribe<RequestPumpState>([&](const RequestPumpState &) { ++pumpStateRequests; }));
    EXPECT_TRUE(
        mEventDispatcher.subscribe<RequestPowerState>([&](const RequestPowerState &) { ++powerStateRequests; }));
    EXPECT_CALL(mMockHmiDevice, init()).Times(1);

    // Act
    mHmiService.init();
    mHmiService.flushWork();

    // Assert
    EXPECT_EQ(pumpStateRequests, 1);
    EXPECT_EQ(powerStateRequests, 1);
}

TEST_F(HmiServiceTest, onUserBtPairingRequest_Should_Call_HmiDevice_OnUserBtPairingRequest)
{
    // Arrange
    struct bt_conn *conn = nullptr;
    uint32_t passkey = 123456;
    EXPECT_CALL(mMockHmiDevice, init()).Times(1);
    EXPECT_CALL(mMockHmiDevice, onUserBtPairingRequest(conn, passkey)).Times(1);

    // Act
    mHmiService.init();
    mEventDispatcher.dispatch<BtPassKeyConfirmRequest>({conn, passkey});
    mHmiService.flushWork();

    // Assert
}

TEST_F(HmiServiceTest, userBtPairingResponse_Should_Dispatch_BtPassKeyConfirmResponse)
{
    // Arrange
    struct bt_conn *conn = nullptr;
    bool accepted = true;
    int count = 0;
    EXPECT_CALL(mMockHmiDevice, init()).Times(1);
    EXPECT_TRUE(mEventDispatcher.subscribe<BtPassKeyConfirmResponse>([&](const BtPassKeyConfirmResponse &response) {
        count++;
        EXPECT_EQ(response.conn, conn);
        EXPECT_EQ(response.accept, accepted);
    }));

    // Act
    mHmiService.init();
    static_cast<IHmiCallback &>(mHmiService).userBtPairingResponse(conn, accepted);
    mHmiService.flushWork();

    // Assert
    EXPECT_EQ(count, 1);
}

TEST_F(HmiServiceTest, pumpTherapySnapshot_Should_UpdateViewModelAndNotifyDevice)
{
    // Arrange
    HmiState captured{};
    EXPECT_CALL(mMockHmiDevice, onStateUpdated(_)).WillRepeatedly(SaveArg<0>(&captured));
    PumpTherapySnapshot snap{};
    snap.activeMode = PumpActiveMode::IDLE;
    snap.reservoirAttached = true;
    snap.reservoirLevelKnown = true;
    snap.reservoirLevelUnits = 185.0f;
    snap.primed = true;
    snap.scheduledBasalRateUph = 0.85f;
    snap.effectiveBasalRateUph = 1.50f;
    snap.activeTbr.active = true;
    snap.activeTbr.rateUph = 1.50f;

    // Act
    mEventDispatcher.dispatch(snap);
    mHmiService.flushWork();

    // Assert
    EXPECT_TRUE(captured.hasPumpState);
    EXPECT_FLOAT_EQ(captured.pump.reservoirLevelUnits, 185.0f);
    EXPECT_FLOAT_EQ(captured.pump.effectiveBasalRateUph, 1.50f);
    EXPECT_TRUE(captured.pump.activeTbr.active);
}

TEST_F(HmiServiceTest, batteryAndBluetoothUpdates_Should_UpdateViewModel)
{
    // Arrange
    BatteryStatus battery{};
    battery.voltageMv = 3920U;
    battery.socPercent = 84U;
    battery.level = BatteryLevel::NORMAL;
    battery.chargeState = ChargeState::DISCHARGING;
    battery.batteryValid = true;

    // Act
    mEventDispatcher.dispatch(battery);
    mEventDispatcher.dispatch<BtBluetoothStateChanged>({nullptr, BtState::BT_STATE_CONNECTED});
    mHmiService.flushWork();
    const HmiState state = mHmiService.getState();

    // Assert
    EXPECT_TRUE(state.hasBatteryState);
    EXPECT_EQ(state.battery.socPercent, 84U);
    EXPECT_TRUE(state.btConnected);
}

TEST_F(HmiServiceTest, annunciationsAndRejections_Should_TrackActiveList)
{
    // Arrange
    mEventDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::BATTERY_LOW, false});
    mEventDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::DATE_TIME_ISSUE, false});
    mEventDispatcher.dispatch(SafetyRejectionEvent{SafetyRejectReason::USB_WEAR_INTERLOCK, 2.5f});

    // Act
    mHmiService.flushWork();
    const HmiState withAlarms = mHmiService.getState();
    mEventDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::BATTERY_LOW, true});
    mHmiService.flushWork();
    const HmiState afterCancel = mHmiService.getState();

    // Assert
    EXPECT_EQ(withAlarms.activeAnnunciationCount, 2U);
    EXPECT_TRUE(withAlarms.hasAnnunciation(AnnunciationType::BATTERY_LOW));
    EXPECT_TRUE(withAlarms.hasAnnunciation(AnnunciationType::DATE_TIME_ISSUE));
    EXPECT_EQ(withAlarms.lastRejection.reason, SafetyRejectReason::USB_WEAR_INTERLOCK);
    EXPECT_EQ(withAlarms.rejectionSequence, 1U);
    EXPECT_EQ(afterCancel.activeAnnunciationCount, 1U);
    EXPECT_FALSE(afterCancel.hasAnnunciation(AnnunciationType::BATTERY_LOW));
    EXPECT_TRUE(afterCancel.hasAnnunciation(AnnunciationType::DATE_TIME_ISSUE));
}

TEST_F(HmiServiceTest, completedBolusProgress_Should_RecordLastBolus)
{
    // Arrange
    BolusProgressUpdate progress{3.0f, 1700000000, 3.0f, 1700000060, true, DeliveryKind::BOLUS};
    EXPECT_CALL(mMockHmiDevice, onBolusProgressUpdate(_)).Times(1);

    // Act
    mEventDispatcher.dispatch(progress);
    mHmiService.flushWork();
    const HmiState state = mHmiService.getState();

    // Assert
    EXPECT_TRUE(state.hasLastBolus);
    EXPECT_FLOAT_EQ(state.lastBolusUnits, 3.0f);
    EXPECT_EQ(state.lastBolusTimestamp, 1700000060);
}

TEST_F(HmiServiceTest, completedBasalMicroBolus_Should_NotOverwriteLastUserBolus)
{
    // Arrange
    BolusProgressUpdate userBolus{3.0f, 1700000000, 3.0f, 1700000060, true, DeliveryKind::BOLUS};
    BolusProgressUpdate basalTick{0.05f, 1700000300, 0.05f, 1700000305, true, DeliveryKind::BASAL};
    EXPECT_CALL(mMockHmiDevice, onBolusProgressUpdate(_)).Times(1);

    // Act
    mEventDispatcher.dispatch(userBolus);
    mHmiService.flushWork();
    mEventDispatcher.dispatch(basalTick);
    mHmiService.flushWork();
    const HmiState state = mHmiService.getState();

    // Assert
    EXPECT_TRUE(state.hasLastBolus);
    EXPECT_FLOAT_EQ(state.lastBolusUnits, 3.0f);
    EXPECT_EQ(state.lastBolusTimestamp, 1700000060);
}
