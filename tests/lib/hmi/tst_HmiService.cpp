#include <cstring>
#include <dfu/DfuServiceMessages.h>
#include <gtest/gtest.h>
#include <hmi/HmiService.h>
#include <vector>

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
    snap.timeZone.source = TimeZoneSource::OTHER;
    snap.activeMode = PumpActiveMode::IDLE;
    snap.reservoirAttached = true;
    snap.reservoirLevelKnown = true;
    snap.reservoirLevelUnits = 185.0f;
    snap.primed = true;
    snap.deliveryReady = true;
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

TEST_F(HmiServiceTest, bluetoothIcon_Should_StayOn_When_AnotherPhoneIsStillConnected)
{
    // Act
    mEventDispatcher.dispatch<BtBluetoothStateChanged>({nullptr, BtState::BT_STATE_DISCONNECTED, 1U});
    const bool withOther = mHmiService.getState().btConnected;
    mEventDispatcher.dispatch<BtBluetoothStateChanged>({nullptr, BtState::BT_STATE_DISCONNECTED, 0U});
    const bool withoutOther = mHmiService.getState().btConnected;
    mHmiService.flushWork();

    // Assert
    EXPECT_TRUE(withOther);
    EXPECT_FALSE(withoutOther);
}

TEST_F(HmiServiceTest, pairingState_Should_ReachTheDisplayInOrder)
{
    // Arrange
    ::testing::InSequence sequence;
    EXPECT_CALL(mMockHmiDevice,
                onBtPairingStateChanged(::testing::Field(&BtPairingStateChanged::state, BtPairingState::OPEN)));
    EXPECT_CALL(mMockHmiDevice,
                onBtPairingStateChanged(::testing::Field(&BtPairingStateChanged::state, BtPairingState::SUCCEEDED)));

    // Act
    mEventDispatcher.dispatch<BtPairingStateChanged>({BtPairingState::OPEN, nullptr, 120U, false});
    mEventDispatcher.dispatch<BtPairingStateChanged>({BtPairingState::SUCCEEDED, nullptr, 0U, true});
    mHmiService.flushWork();
}

TEST_F(HmiServiceTest, btPairingModeRequest_Should_DispatchRequest)
{
    // Arrange
    std::vector<bool> requests;
    ASSERT_TRUE(mEventDispatcher.subscribe<BtPairingModeRequest>(
        [&](const BtPairingModeRequest &request) { requests.push_back(request.enable); }));

    // Act
    static_cast<IHmiCallback &>(mHmiService).btPairingModeRequest(true);
    static_cast<IHmiCallback &>(mHmiService).btPairingModeRequest(false);

    // Assert
    EXPECT_EQ(requests, (std::vector<bool>{true, false}));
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

TEST_F(HmiServiceTest, partialBolusCompletion_Should_RecordCanceledBolusSummary)
{
    // Arrange
    BolusProgressUpdate partial{3.0f, 1700000000, 1.25f, 1700000030, true, DeliveryKind::BOLUS};
    BolusProgressUpdate full{2.0f, 1700000100, 2.0f, 1700000160, true, DeliveryKind::BOLUS};

    // Act
    mEventDispatcher.dispatch(partial);
    mHmiService.flushWork();
    const HmiState afterPartial = mHmiService.getState();

    mEventDispatcher.dispatch(full);
    mHmiService.flushWork();
    const HmiState afterFull = mHmiService.getState();

    // Assert
    EXPECT_EQ(afterPartial.lastCanceledBolus.sequence, 1U);
    EXPECT_FLOAT_EQ(afterPartial.lastCanceledBolus.requestedUnits, 3.0f);
    EXPECT_FLOAT_EQ(afterPartial.lastCanceledBolus.deliveredUnits, 1.25f);
    EXPECT_EQ(afterFull.lastCanceledBolus.sequence, 1U);
    EXPECT_FLOAT_EQ(afterFull.lastBolusUnits, 2.0f);
}

TEST_F(HmiServiceTest, hmiCallbacks_Should_DispatchPumpAndRecoveryCommands)
{
    // Arrange
    int bolusCount = 0;
    int stopCount = 0;
    int retractCount = 0;
    int primeCount = 0;
    int clockAckCount = 0;
    int storageResetCount = 0;
    float lastBolusAmt = 0.0f;
    EXPECT_TRUE(mEventDispatcher.subscribe<BolusRequest>([&](const BolusRequest &req) {
        ++bolusCount;
        lastBolusAmt = req.amount;
    }));
    EXPECT_TRUE(mEventDispatcher.subscribe<StopBolus>([&](const StopBolus &) { ++stopCount; }));
    EXPECT_TRUE(mEventDispatcher.subscribe<RetractRequest>([&](const RetractRequest &) { ++retractCount; }));
    EXPECT_TRUE(mEventDispatcher.subscribe<PrimeRequest>([&](const PrimeRequest &) { ++primeCount; }));
    EXPECT_TRUE(
        mEventDispatcher.subscribe<ClockJumpAcknowledge>([&](const ClockJumpAcknowledge &) { ++clockAckCount; }));
    EXPECT_TRUE(mEventDispatcher.subscribe<StorageFaultReset>([&](const StorageFaultReset &) { ++storageResetCount; }));

    // Act
    auto &cb = static_cast<IHmiCallback &>(mHmiService);
    cb.bolusRequest(2.25f, 1700000500);
    cb.stopBolusRequest();
    cb.retractRequest();
    cb.primeRequest();
    cb.clockJumpAcknowledgeRequest();
    cb.storageFaultResetRequest();

    // Assert
    EXPECT_EQ(bolusCount, 1);
    EXPECT_FLOAT_EQ(lastBolusAmt, 2.25f);
    EXPECT_EQ(stopCount, 1);
    EXPECT_EQ(retractCount, 1);
    EXPECT_EQ(primeCount, 1);
    EXPECT_EQ(clockAckCount, 1);
    EXPECT_EQ(storageResetCount, 1);
}

TEST_F(HmiServiceTest, alarmPriorityAndAcknowledge_Should_SurfaceHighestUnacknowledgedFirst)
{
    // Arrange
    mEventDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::TBR_OVER, false});
    mEventDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::BATTERY_LOW, false});
    mEventDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::OCCLUSION_DETECTED, false});
    mHmiService.flushWork();

    // Act & Assert — CRITICAL surfaces first
    const HmiState initial = mHmiService.getState();
    ASSERT_TRUE(initial.highestUnacknowledgedAlarm().has_value());
    EXPECT_EQ(initial.highestUnacknowledgedAlarm()->type, AnnunciationType::OCCLUSION_DETECTED);
    EXPECT_EQ(initial.highestUnacknowledgedAlarm()->severity, AlarmSeverity::CRITICAL);
    EXPECT_EQ(initial.unacknowledgedAlarmCount(), 3U);

    // Acknowledge CRITICAL -> WARNING surfaces next
    auto &cb = static_cast<IHmiCallback &>(mHmiService);
    cb.acknowledgeAlarm(AnnunciationType::OCCLUSION_DETECTED);
    mHmiService.flushWork();
    const HmiState afterFirstAck = mHmiService.getState();
    EXPECT_TRUE(afterFirstAck.isAnnunciationAcknowledged(AnnunciationType::OCCLUSION_DETECTED));
    ASSERT_TRUE(afterFirstAck.highestUnacknowledgedAlarm().has_value());
    EXPECT_EQ(afterFirstAck.highestUnacknowledgedAlarm()->type, AnnunciationType::BATTERY_LOW);
    EXPECT_EQ(afterFirstAck.unacknowledgedAlarmCount(), 2U);

    // Acknowledge remaining -> TBR_OVER (one-shot INFO) clears completely; persistent faults remain active until
    // cleared
    cb.acknowledgeAlarm(AnnunciationType::BATTERY_LOW);
    cb.acknowledgeAlarm(AnnunciationType::TBR_OVER);
    mHmiService.flushWork();
    const HmiState allAcked = mHmiService.getState();
    EXPECT_FALSE(allAcked.highestUnacknowledgedAlarm().has_value());
    EXPECT_EQ(allAcked.unacknowledgedAlarmCount(), 0U);
    EXPECT_FALSE(allAcked.hasAnnunciation(AnnunciationType::TBR_OVER));
    EXPECT_TRUE(allAcked.hasAnnunciation(AnnunciationType::OCCLUSION_DETECTED));
    EXPECT_TRUE(allAcked.hasAnnunciation(AnnunciationType::BATTERY_LOW));
    ASSERT_TRUE(allAcked.highestActiveAlarm().has_value());
    EXPECT_EQ(allAcked.highestActiveAlarm()->type, AnnunciationType::OCCLUSION_DETECTED);

    // Cancel and re-raise OCCLUSION_DETECTED -> re-armed as unacknowledged
    mEventDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::OCCLUSION_DETECTED, true});
    mEventDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::OCCLUSION_DETECTED, false});
    mHmiService.flushWork();
    const HmiState rearmed = mHmiService.getState();
    EXPECT_FALSE(rearmed.isAnnunciationAcknowledged(AnnunciationType::OCCLUSION_DETECTED));
    ASSERT_TRUE(rearmed.highestUnacknowledgedAlarm().has_value());
    EXPECT_EQ(rearmed.highestUnacknowledgedAlarm()->type, AnnunciationType::OCCLUSION_DETECTED);
}

TEST_F(HmiServiceTest, pumpStatusPartialUpdate_Should_UpdateReservoirAndPrimedFields)
{
    // Arrange
    PumpStatus status{};
    status.reservoirAttached = true;
    status.reservoirLevel = SFloat(142.5f);
    status.primed = true;

    // Act
    mEventDispatcher.dispatch(status);
    mHmiService.flushWork();
    const HmiState state = mHmiService.getState();

    // Assert
    EXPECT_TRUE(state.hasPumpState);
    EXPECT_TRUE(state.pump.reservoirAttached);
    EXPECT_TRUE(state.pump.reservoirLevelKnown);
    EXPECT_NEAR(state.pump.reservoirLevelUnits, 142.5f, 0.5f);
    EXPECT_TRUE(state.pump.primed);
}

TEST(AlarmPolicyTest, allRejectReasonsAndAnnunciations_Should_HaveValidMessages)
{
    // Arrange
    const SafetyRejectReason reasons[] = {
        SafetyRejectReason::NONE,
        SafetyRejectReason::INVALID_INPUT,
        SafetyRejectReason::CLOCK_JUMP,
        SafetyRejectReason::FAULT_LOCKOUT,
        SafetyRejectReason::USB_WEAR_INTERLOCK,
        SafetyRejectReason::NOT_CALIBRATED,
        SafetyRejectReason::RESERVOIR_DETACHED,
        SafetyRejectReason::NOT_PRIMED,
        SafetyRejectReason::INSUFFICIENT_RESERVOIR,
        SafetyRejectReason::PUMP_BUSY,
        SafetyRejectReason::EXCEEDS_MAX_SINGLE_BOLUS,
        SafetyRejectReason::EXCEEDS_MAX_BASAL_RATE,
        SafetyRejectReason::EXCEEDS_MAX_HOURLY_DELIVERY,
        SafetyRejectReason::STORAGE_ERROR,
    };
    const AnnunciationType alarms[] = {
        AnnunciationType::SYSTEM_ISSUE,
        AnnunciationType::MECHANICAL_ISSUE,
        AnnunciationType::OCCLUSION_DETECTED,
        AnnunciationType::RESERVOIR_ISSUE,
        AnnunciationType::RESERVOIR_EMPTY,
        AnnunciationType::RESERVOIR_LOW,
        AnnunciationType::PRIMING_ISSUE,
        AnnunciationType::INFUSION_SET_INCOMPLETE,
        AnnunciationType::INFUSION_SET_DETACHED,
        AnnunciationType::POWER_SOURCE_INSUFFICIENT,
        AnnunciationType::BATTERY_EMPTY,
        AnnunciationType::BATTERY_LOW,
        AnnunciationType::BATTERY_MEDIUM,
        AnnunciationType::BATTERY_FULL,
        AnnunciationType::TEMPERATURE_OUT_OF_RANGE,
        AnnunciationType::AIR_PRESSURE_OUT_OF_RANGE,
        AnnunciationType::BOLUS_CANCELED,
        AnnunciationType::TBR_OVER,
        AnnunciationType::TBR_CANCELED,
        AnnunciationType::MAX_DELIVERY,
        AnnunciationType::DATE_TIME_ISSUE,
        AnnunciationType::TEMPERATURE,
    };

    // Act & Assert
    for (SafetyRejectReason r : reasons)
    {
        const RejectionMessage msg = hmi_policy::getRejectionMessage(r);
        ASSERT_NE(msg.title, nullptr);
        ASSERT_NE(msg.detail, nullptr);
        EXPECT_GT(std::strlen(msg.title), 0U);
        EXPECT_GT(std::strlen(msg.detail), 0U);
    }
    for (AnnunciationType a : alarms)
    {
        const AlarmMetadata meta = hmi_policy::getAlarmMetadata(a);
        ASSERT_NE(meta.title, nullptr);
        ASSERT_NE(meta.action, nullptr);
        EXPECT_GT(std::strlen(meta.title), 0U);
        EXPECT_GT(std::strlen(meta.action), 0U);
    }
}

TEST_F(HmiServiceTest, transientRejections_Should_ClearOnRecoveryWhileRetainingRealFaultLockout)
{
    // Arrange — Prime rejected while USB attached: PumpService raises SYSTEM_ISSUE with usbConnected=true,
    // faultLockout=false
    PumpTherapySnapshot usbSnap{};
    usbSnap.timeZone.source = TimeZoneSource::OTHER;
    usbSnap.usbConnected = true;
    usbSnap.deliveryReady = false;
    usbSnap.faultLockout = false;
    usbSnap.deliveryReady = true;
    usbSnap.reservoirAttached = true;
    usbSnap.reservoirLevelKnown = true;
    usbSnap.reservoirLevelUnits = 150.0f;
    usbSnap.primed = false;
    usbSnap.deliveryReady = false;
    mEventDispatcher.dispatch(usbSnap);
    mEventDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::SYSTEM_ISSUE, false});
    mHmiService.flushWork();

    // Act — Ack while USB is still attached, then unplug USB and complete priming
    static_cast<IHmiCallback &>(mHmiService).acknowledgeAlarm(AnnunciationType::SYSTEM_ISSUE);
    mHmiService.flushWork();

    PumpTherapySnapshot recoveredSnap = usbSnap;
    recoveredSnap.usbConnected = false;
    recoveredSnap.deliveryReady = true;
    recoveredSnap.primed = true;
    recoveredSnap.deliveryReady = true;
    mEventDispatcher.dispatch(recoveredSnap);
    mHmiService.flushWork();

    // Assert — transient SYSTEM_ISSUE cleared on recovery; Bolus is eligible again
    const HmiState recovered = mHmiService.getState();
    EXPECT_FALSE(recovered.hasAnnunciation(AnnunciationType::SYSTEM_ISSUE));
    EXPECT_FALSE(recovered.isBolusBlocked());

    // Act — RESERVOIR_ISSUE and RESERVOIR_EMPTY clear once reservoir is reattached with insulin
    mEventDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::RESERVOIR_ISSUE, false});
    mEventDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::RESERVOIR_EMPTY, false});
    mHmiService.flushWork();
    EXPECT_TRUE(mHmiService.getState().isBolusBlocked());

    mEventDispatcher.dispatch(recoveredSnap);
    mHmiService.flushWork();
    EXPECT_FALSE(mHmiService.getState().hasAnnunciation(AnnunciationType::RESERVOIR_ISSUE));
    EXPECT_FALSE(mHmiService.getState().hasAnnunciation(AnnunciationType::RESERVOIR_EMPTY));
    EXPECT_FALSE(mHmiService.getState().isBolusBlocked());

    // Act — Real storage fault lockout MUST retain SYSTEM_ISSUE and keep Bolus blocked
    PumpTherapySnapshot faultSnap = recoveredSnap;
    faultSnap.faultLockout = true;
    faultSnap.deliveryReady = false;
    mEventDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::SYSTEM_ISSUE, false});
    mEventDispatcher.dispatch(faultSnap);
    mHmiService.flushWork();

    const HmiState locked = mHmiService.getState();
    EXPECT_TRUE(locked.hasAnnunciation(AnnunciationType::SYSTEM_ISSUE));
    EXPECT_TRUE(locked.isBolusBlocked());
}

TEST_F(HmiServiceTest, criticalBatteryAlarm_Should_BlockBolusEligibility)
{
    // Arrange — healthy primed pump
    PumpTherapySnapshot healthy{};
    healthy.timeZone.source = TimeZoneSource::OTHER;
    healthy.reservoirAttached = true;
    healthy.reservoirLevelKnown = true;
    healthy.reservoirLevelUnits = 150.0f;
    healthy.primed = true;
    healthy.deliveryReady = true;
    mEventDispatcher.dispatch(healthy);
    mHmiService.flushWork();
    EXPECT_FALSE(mHmiService.getState().isBolusBlocked());

    // Act — BATTERY_EMPTY arrives (even after Ack, it remains active until cleared)
    mEventDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::BATTERY_EMPTY, false});
    mHmiService.flushWork();
    EXPECT_TRUE(mHmiService.getState().isBolusBlocked());

    static_cast<IHmiCallback &>(mHmiService).acknowledgeAlarm(AnnunciationType::BATTERY_EMPTY);
    mHmiService.flushWork();
    EXPECT_TRUE(mHmiService.getState().isBolusBlocked());

    // Act — BATTERY_EMPTY clears -> eligible again
    mEventDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::BATTERY_EMPTY, true});
    mHmiService.flushWork();
    EXPECT_FALSE(mHmiService.getState().isBolusBlocked());
}

TEST_F(HmiServiceTest, rebootReconciliationSystemIssue_Should_SurvivePumpStatusAndClearOnExplicitAck)
{
    // Arrange — replay PumpService reboot reconciliation sequence: SYSTEM_ISSUE -> PumpStatus -> PumpTherapySnapshot
    // with USB disconnected and no storage fault lockout
    mEventDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::SYSTEM_ISSUE, false});
    PumpStatus status{};
    status.reservoirAttached = true;
    status.reservoirLevel = SFloat(100.0f);
    status.primed = true;
    mEventDispatcher.dispatch(status);

    PumpTherapySnapshot snap{};
    snap.timeZone.source = TimeZoneSource::OTHER;
    snap.reservoirAttached = true;
    snap.reservoirLevelKnown = true;
    snap.reservoirLevelUnits = 100.0f;
    snap.primed = true;
    snap.deliveryReady = true;
    snap.usbConnected = false;
    snap.deliveryReady = true;
    snap.faultLockout = false;
    snap.deliveryReady = true;
    mEventDispatcher.dispatch(snap);
    mHmiService.flushWork();

    // Assert — alert MUST survive snapshot/status updates until explicitly acknowledged
    const HmiState beforeAck = mHmiService.getState();
    EXPECT_TRUE(beforeAck.hasAnnunciation(AnnunciationType::SYSTEM_ISSUE));
    EXPECT_TRUE(beforeAck.highestUnacknowledgedAlarm().has_value());

    // Act — explicit user Ack clears non-lockout reconciliation alert
    static_cast<IHmiCallback &>(mHmiService).acknowledgeAlarm(AnnunciationType::SYSTEM_ISSUE);
    mHmiService.flushWork();

    const HmiState afterAck = mHmiService.getState();
    EXPECT_FALSE(afterAck.hasAnnunciation(AnnunciationType::SYSTEM_ISSUE));
    EXPECT_FALSE(afterAck.isBolusBlocked());
}

TEST_F(HmiServiceTest, usbAbortOrdering_Should_ClearAfterAckAndUnplugWithoutClearingUnackedRebootAlert)
{
    // Arrange — Case 1: USB interrupts active bolus (SYSTEM_ISSUE arrives BEFORE usbConnected=true)
    PumpTherapySnapshot delivering{};
    delivering.timeZone.source = TimeZoneSource::OTHER;
    delivering.activeMode = PumpActiveMode::DELIVERING_BOLUS;
    delivering.reservoirAttached = true;
    delivering.reservoirLevelKnown = true;
    delivering.reservoirLevelUnits = 150.0f;
    delivering.primed = true;
    delivering.deliveryReady = true;
    delivering.usbConnected = false;
    delivering.deliveryReady = true;
    delivering.faultLockout = false;
    delivering.deliveryReady = true;
    mEventDispatcher.dispatch(delivering);
    mHmiService.flushWork();

    // PumpService::handleUsbStateSync dispatches SYSTEM_ISSUE before publishing usbConnected=true
    mEventDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::SYSTEM_ISSUE, false});
    PumpTherapySnapshot usbIdle = delivering;
    usbIdle.activeMode = PumpActiveMode::IDLE;
    usbIdle.usbConnected = true;
    usbIdle.deliveryReady = false;
    mEventDispatcher.dispatch(usbIdle);
    mHmiService.flushWork();

    // User acknowledges while USB is still connected, then unplugs USB
    static_cast<IHmiCallback &>(mHmiService).acknowledgeAlarm(AnnunciationType::SYSTEM_ISSUE);
    mHmiService.flushWork();

    PumpTherapySnapshot unplugged = usbIdle;
    unplugged.usbConnected = false;
    unplugged.deliveryReady = true;
    mEventDispatcher.dispatch(unplugged);
    mHmiService.flushWork();

    // Assert — already-acknowledged USB abort alert clears cleanly on unplug
    const HmiState afterUnplug = mHmiService.getState();
    EXPECT_FALSE(afterUnplug.hasAnnunciation(AnnunciationType::SYSTEM_ISSUE));
    EXPECT_FALSE(afterUnplug.isBolusBlocked());

    // Arrange — Case 2: Unrelated unacknowledged reboot SYSTEM_ISSUE must NOT clear on USB plug/unplug
    mEventDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::SYSTEM_ISSUE, false});
    mEventDispatcher.dispatch(usbIdle);
    mEventDispatcher.dispatch(unplugged);
    mHmiService.flushWork();

    // Assert — still present and unacknowledged until explicit user Ack
    EXPECT_TRUE(mHmiService.getState().hasAnnunciation(AnnunciationType::SYSTEM_ISSUE));
    EXPECT_TRUE(mHmiService.getState().highestUnacknowledgedAlarm().has_value());
}

TEST_F(HmiServiceTest, alarmAcknowledge_Should_CloseAlarm_When_ItComesFromThePhone)
{
    // Arrange
    mEventDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::OCCLUSION_DETECTED, false});
    ASSERT_TRUE(mHmiService.getState().highestUnacknowledgedAlarm().has_value());

    // Act
    mEventDispatcher.dispatch(AlarmAcknowledge{AnnunciationType::OCCLUSION_DETECTED});
    mHmiService.flushWork();

    // Assert: the popup goes, the alarm stays listed because its cause is still there
    EXPECT_FALSE(mHmiService.getState().highestUnacknowledgedAlarm().has_value());
    EXPECT_TRUE(mHmiService.getState().hasAnnunciation(AnnunciationType::OCCLUSION_DETECTED));
}

TEST_F(HmiServiceTest, recoveryAndChimeCallbacks_Should_DispatchClassCEvents)
{
    // Arrange
    int occlusionClearCount = 0;
    int hardwareClearCount = 0;
    std::vector<AlarmAcknowledge> acks;
    std::vector<HmiAudioRequest> chimes;
    mEventDispatcher.subscribe<ClearOcclusionFault>([&](const ClearOcclusionFault &) { ++occlusionClearCount; });
    mEventDispatcher.subscribe<ClearHardwareFault>([&](const ClearHardwareFault &) { ++hardwareClearCount; });
    mEventDispatcher.subscribe<AlarmAcknowledge>([&](const AlarmAcknowledge &a) { acks.push_back(a); });
    mEventDispatcher.subscribe<HmiAudioRequest>([&](const HmiAudioRequest &r) { chimes.push_back(r); });

    // Act
    auto &cb = static_cast<IHmiCallback &>(mHmiService);
    cb.clearOcclusionFaultRequest();
    cb.clearHardwareFaultRequest();
    cb.acknowledgeAlarm(AnnunciationType::OCCLUSION_DETECTED);
    cb.playChime(AudioTone::HMI_KEY_CLICK);

    // Assert
    EXPECT_EQ(occlusionClearCount, 1);
    EXPECT_EQ(hardwareClearCount, 1);
    ASSERT_EQ(acks.size(), 1U);
    EXPECT_EQ(acks[0].annunciation, AnnunciationType::OCCLUSION_DETECTED);
    ASSERT_EQ(chimes.size(), 1U);
    EXPECT_EQ(chimes[0].tone, AudioTone::HMI_KEY_CLICK);
}

TEST_F(HmiServiceTest, reconcilePumpState_Should_PreservePersistedReservoirEmptyLockout)
{
    // Arrange — RESERVOIR_EMPTY is latched in faultLockoutMask even if status reports >0 U
    PumpTherapySnapshot emptyLocked{};
    emptyLocked.timeZone.source = TimeZoneSource::OTHER;
    emptyLocked.reservoirAttached = true;
    emptyLocked.reservoirLevelKnown = true;
    emptyLocked.reservoirLevelUnits = 100.0f;
    emptyLocked.primed = false;
    emptyLocked.deliveryReady = false;
    emptyLocked.faultLockout = true;
    emptyLocked.deliveryReady = false;
    emptyLocked.faultLockoutMask = FaultLockoutFlags::RESERVOIR_EMPTY;

    // Act
    mEventDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::RESERVOIR_EMPTY, false});
    mEventDispatcher.dispatch(emptyLocked);
    mHmiService.flushWork();

    // Assert — RESERVOIR_EMPTY remains active while persisted lockout bit is set
    EXPECT_TRUE(mHmiService.getState().hasAnnunciation(AnnunciationType::RESERVOIR_EMPTY));
    EXPECT_TRUE(mHmiService.getState().isBolusBlocked());
}

TEST_F(HmiServiceTest, therapyCallbacks_Should_DispatchTempBasalAndProfileEvents)
{
    // Arrange
    std::vector<TempBasalRequest> tbrRequests;
    int cancelTbrCount = 0;
    std::vector<BasalProfileUpdate> profileUpdates;
    mEventDispatcher.subscribe<TempBasalRequest>([&](const TempBasalRequest &req) { tbrRequests.push_back(req); });
    mEventDispatcher.subscribe<CancelTempBasal>([&](const CancelTempBasal &) { ++cancelTbrCount; });
    mEventDispatcher.subscribe<BasalProfileUpdate>(
        [&](const BasalProfileUpdate &upd) { profileUpdates.push_back(upd); });

    BasalProfile profile{};
    profile.segmentCount = 2U;
    profile.segments[0] = BasalSegment{0U, 0.65f};
    profile.segments[1] = BasalSegment{360U, 0.90f};

    // Act
    auto &cb = static_cast<IHmiCallback &>(mHmiService);
    cb.tempBasalRequest(1.50f, 90U, 1700000100);
    cb.cancelTempBasalRequest();
    cb.basalProfileUpdateRequest(profile);

    // Assert
    ASSERT_EQ(tbrRequests.size(), 1U);
    EXPECT_FLOAT_EQ(tbrRequests[0].rateUph, 1.50f);
    EXPECT_EQ(tbrRequests[0].durationMinutes, 90U);
    EXPECT_EQ(tbrRequests[0].timestamp, 1700000100);
    EXPECT_EQ(cancelTbrCount, 1);
    ASSERT_EQ(profileUpdates.size(), 1U);
    EXPECT_EQ(profileUpdates[0].profile.segmentCount, 2U);
    EXPECT_FLOAT_EQ(profileUpdates[0].profile.segments[0].rateUph, 0.65f);
    EXPECT_EQ(profileUpdates[0].profile.segments[1].startMinuteOfDay, 360U);
    EXPECT_FLOAT_EQ(profileUpdates[0].profile.segments[1].rateUph, 0.90f);
}

TEST_F(HmiServiceTest, safetyLimitsAndSettingsCallbacks_Should_DispatchAndUpdateState)
{
    // Arrange
    std::vector<SafetyLimitsUpdate> limitUpdates;
    std::vector<HmiAudioRequest> chimes;
    int pumpStateRequests = 0;
    mEventDispatcher.subscribe<SafetyLimitsUpdate>([&](const SafetyLimitsUpdate &upd) { limitUpdates.push_back(upd); });
    mEventDispatcher.subscribe<HmiAudioRequest>([&](const HmiAudioRequest &req) { chimes.push_back(req); });
    mEventDispatcher.subscribe<RequestPumpState>([&](const RequestPumpState &) { ++pumpStateRequests; });

    SafetyLimits child = SafetyLimits::defaultsFor(PatientType::CHILD);

    // Act — safety limits update
    auto &cb = static_cast<IHmiCallback &>(mHmiService);
    cb.safetyLimitsUpdateRequest(child);

    // Act — mute HMI chimes, attempt chime, then unmute
    cb.setHmiChimesMuted(true);
    cb.playChime(AudioTone::HMI_KEY_CLICK);
    cb.setHmiChimesMuted(false);
    cb.playChime(AudioTone::HMI_CONFIRM);

    // Act — display timeout clamping (low, valid, high)
    cb.setDisplayTimeoutSec(5U);
    EXPECT_EQ(mHmiService.getState().displayTimeoutSec, 15U);
    cb.setDisplayTimeoutSec(60U);
    EXPECT_EQ(mHmiService.getState().displayTimeoutSec, 60U);
    cb.setDisplayTimeoutSec(999U);
    EXPECT_EQ(mHmiService.getState().displayTimeoutSec, 120U);

    // Act — time and time zone go to PumpService, which checks them
    std::vector<SetClock> clocks;
    std::vector<SetTimeZone> zones;
    std::vector<SetConfirmPhoneTimeZone> confirms;
    int refusals = 0;
    mEventDispatcher.subscribe<SetClock>([&](const SetClock &ev) { clocks.push_back(ev); });
    mEventDispatcher.subscribe<SetTimeZone>([&](const SetTimeZone &ev) { zones.push_back(ev); });
    mEventDispatcher.subscribe<SetConfirmPhoneTimeZone>(
        [&](const SetConfirmPhoneTimeZone &ev) { confirms.push_back(ev); });
    mEventDispatcher.subscribe<RefusePhoneTimeZone>([&](const RefusePhoneTimeZone &) { ++refusals; });
    TimeZoneSetting zone{};
    zone.source = TimeZoneSource::OTHER;
    cb.setDateTimeRequest(1767268800); // 2026-01-01 12:00:00 UTC
    cb.setTimeZoneRequest(zone);
    cb.setConfirmPhoneTimeZoneRequest(false);
    cb.refusePhoneTimeZoneRequest();

    mHmiService.flushWork();

    // Assert
    ASSERT_EQ(limitUpdates.size(), 1U);
    EXPECT_EQ(limitUpdates[0].limits.patientType, PatientType::CHILD);
    EXPECT_FLOAT_EQ(limitUpdates[0].limits.maxSingleBolusUnits, child.maxSingleBolusUnits);
    ASSERT_EQ(chimes.size(), 1U);
    EXPECT_EQ(chimes[0].tone, AudioTone::HMI_CONFIRM);
    EXPECT_FALSE(mHmiService.getState().hmiChimesMuted);
    ASSERT_EQ(clocks.size(), 1U);
    EXPECT_EQ(clocks[0].time, 1767268800);
    ASSERT_EQ(zones.size(), 1U);
    EXPECT_EQ(zones[0].setting.source, TimeZoneSource::OTHER);
    ASSERT_EQ(confirms.size(), 1U);
    EXPECT_FALSE(confirms[0].confirm);
    EXPECT_EQ(refusals, 1);
}

TEST_F(HmiServiceTest, clinicalUsbUpdateModePath_Should_WorkWithoutShellOrAutoDfu)
{
    // Assert — clinical build configuration has neither shell nor bench auto-DFU enabled
#if defined(CONFIG_IB_SHELL) || defined(CONFIG_IB_DEBUG_USB_DFU_AUTO)
    FAIL() << "Clinical HMI DFU test must run with CONFIG_IB_SHELL=n and CONFIG_IB_DEBUG_USB_DFU_AUTO=n";
#endif

    // Arrange — simulate DfuService rejecting when USB disconnected, then activating when USB connected
    int enterRequests = 0;
    bool usbConnected = false;
    mEventDispatcher.subscribe<EnterUpdateModeRequest>([&](const EnterUpdateModeRequest &) {
        ++enterRequests;
        if (!usbConnected)
        {
            mEventDispatcher.dispatch(UpdateModeStatusEvent{false, true});
        }
        else
        {
            mEventDispatcher.dispatch(UpdateModeStatusEvent{true, false});
        }
    });

    auto &cb = static_cast<IHmiCallback &>(mHmiService);

    // Act 1 — request DFU while USB-C disconnected (must fail closed)
    cb.enterUpdateModeRequest();
    mHmiService.flushWork();

    // Assert 1
    EXPECT_EQ(enterRequests, 1);
    EXPECT_FALSE(mHmiService.getState().updateModeActive);
    EXPECT_TRUE(mHmiService.getState().updateModeRejected);
    const uint32_t rejectedSeq = mHmiService.getState().updateModeSequence;
    EXPECT_GT(rejectedSeq, 0U);

    // Act 2 — connect USB-C and confirm DFU again
    usbConnected = true;
    cb.enterUpdateModeRequest();
    mHmiService.flushWork();

    // Assert 2
    EXPECT_EQ(enterRequests, 2);
    EXPECT_TRUE(mHmiService.getState().updateModeActive);
    EXPECT_FALSE(mHmiService.getState().updateModeRejected);
    EXPECT_GT(mHmiService.getState().updateModeSequence, rejectedSeq);
}

TEST_F(HmiServiceTest, therapyRequests_Should_SayTheyComeFromTheScreen)
{
    // Arrange
    std::vector<RequestSource> sources;
    mEventDispatcher.subscribe<StopTherapy>([&](const StopTherapy &r) { sources.push_back(r.request.source); });
    mEventDispatcher.subscribe<ResumeTherapy>([&](const ResumeTherapy &r) { sources.push_back(r.request.source); });
    mEventDispatcher.subscribe<BolusRequest>([&](const BolusRequest &r) { sources.push_back(r.request.source); });
    auto &cb = static_cast<IHmiCallback &>(mHmiService);

    // Act
    cb.stopTherapyRequest();
    cb.resumeTherapyRequest();
    cb.bolusRequest(1.0f, 1700000100);

    // Assert
    EXPECT_EQ(sources, std::vector<RequestSource>(3U, RequestSource::PUMP_SCREEN));
}

TEST_F(HmiServiceTest, phoneCommands_Should_GiveATone_UnlessCommandedOrMuted)
{
    // Arrange
    int tones = 0;
    mEventDispatcher.subscribe<HmiAudioRequest>([&](const HmiAudioRequest &) { ++tones; });
    mHmiService.init();
    PumpTherapySnapshot snap{};
    const auto startBolus = [&](RequestSource source, BolusActivationType type) {
        tones = 0;
        ++snap.activeBolusId;
        snap.activeBolus = ActiveBolus{1.0f, source, type};
        mEventDispatcher.dispatch(snap);
        mEventDispatcher.dispatch(snap); // Only at the start
        return tones;
    };

    // Act and assert
    EXPECT_EQ(startBolus(RequestSource::PHONE, BolusActivationType::MANUAL), 1);
    EXPECT_EQ(startBolus(RequestSource::PHONE, BolusActivationType::UNDETERMINED), 1);
    EXPECT_EQ(startBolus(RequestSource::PHONE, BolusActivationType::COMMANDED), 0);
    EXPECT_EQ(startBolus(RequestSource::PUMP_SCREEN, BolusActivationType::MANUAL), 0);

    tones = 0;
    ++snap.phoneProfileChanges;
    mEventDispatcher.dispatch(snap);
    EXPECT_EQ(tones, 1);

    static_cast<IHmiCallback &>(mHmiService).setHmiChimesMuted(true);
    EXPECT_EQ(startBolus(RequestSource::PHONE, BolusActivationType::MANUAL), 0);
    ++snap.phoneProfileChanges;
    mEventDispatcher.dispatch(snap);
    EXPECT_EQ(tones, 0);
    mHmiService.flushWork();
}
