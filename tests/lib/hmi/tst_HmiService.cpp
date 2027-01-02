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
    PumpTherapySnapshot snap{};
    snap.annunciations.updateAnnunciation(AnnunciationType::BATTERY_LOW, false);
    snap.annunciations.updateAnnunciation(AnnunciationType::DATE_TIME_ISSUE, false);
    mEventDispatcher.dispatch(snap);
    mEventDispatcher.dispatch(SafetyRejectionEvent{SafetyRejectReason::USB_WEAR_INTERLOCK, 2.5f});

    // Act
    mHmiService.flushWork();
    const HmiState withAlarms = mHmiService.getState();
    snap.annunciations.updateAnnunciation(AnnunciationType::BATTERY_LOW, true);
    mEventDispatcher.dispatch(snap);
    mHmiService.flushWork();
    const HmiState afterCancel = mHmiService.getState();

    // Assert
    EXPECT_EQ(withAlarms.pump.annunciations.activeAnnunciationCount, 2U);
    EXPECT_TRUE(withAlarms.hasAnnunciation(AnnunciationType::BATTERY_LOW));
    EXPECT_TRUE(withAlarms.hasAnnunciation(AnnunciationType::DATE_TIME_ISSUE));
    EXPECT_EQ(withAlarms.lastRejection.reason, SafetyRejectReason::USB_WEAR_INTERLOCK);
    EXPECT_EQ(withAlarms.rejectionSequence, 1U);
    EXPECT_EQ(afterCancel.pump.annunciations.activeAnnunciationCount, 1U);
    EXPECT_FALSE(afterCancel.hasAnnunciation(AnnunciationType::BATTERY_LOW));
    EXPECT_TRUE(afterCancel.hasAnnunciation(AnnunciationType::DATE_TIME_ISSUE));
}

TEST_F(HmiServiceTest, staleTherapySnapshot_Should_NotOverwriteNewerAlarm)
{
    // Arrange — newer snapshot (seq 10) carries BATTERY_EMPTY
    PumpTherapySnapshot newer{};
    newer.snapshotSequence = 10U;
    newer.annunciations.updateAnnunciation(AnnunciationType::BATTERY_EMPTY, false);
    mEventDispatcher.dispatch(newer);
    mHmiService.flushWork();
    ASSERT_TRUE(mHmiService.getState().hasAnnunciation(AnnunciationType::BATTERY_EMPTY));

    // Act — older snapshot (seq 9) arrives late without the alarm
    PumpTherapySnapshot stale{};
    stale.snapshotSequence = 9U;
    mEventDispatcher.dispatch(stale);
    mHmiService.flushWork();

    // Assert — BATTERY_EMPTY is preserved
    EXPECT_TRUE(mHmiService.getState().hasAnnunciation(AnnunciationType::BATTERY_EMPTY));
}

TEST_F(HmiServiceTest, completedBolusProgress_Should_RecordLastBolus)
{
    // Arrange
    BolusProgressUpdate progress{3.0f, 1700000000, 3.0f, 1700000060, true, DeliveryKind::BOLUS};
    EXPECT_CALL(mMockHmiDevice, onStateUpdated(_)).Times(1);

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
    EXPECT_CALL(mMockHmiDevice, onStateUpdated(_)).Times(1);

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
    PumpTherapySnapshot snap{};
    snap.annunciations.updateAnnunciation(AnnunciationType::TBR_OVER, false);
    snap.annunciations.updateAnnunciation(AnnunciationType::BATTERY_LOW, false);
    snap.annunciations.updateAnnunciation(AnnunciationType::OCCLUSION_DETECTED, false);
    mEventDispatcher.dispatch(snap);
    mHmiService.flushWork();

    // Act & Assert — CRITICAL surfaces first
    const HmiState initial = mHmiService.getState();
    ASSERT_TRUE(initial.highestUnacknowledgedAlarm().has_value());
    EXPECT_EQ(initial.highestUnacknowledgedAlarm()->type, AnnunciationType::OCCLUSION_DETECTED);
    EXPECT_EQ(initial.highestUnacknowledgedAlarm()->severity, AlarmSeverity::CRITICAL);
    EXPECT_EQ(initial.unacknowledgedAlarmCount(), 3U);

    // PumpService acknowledges CRITICAL -> WARNING surfaces next
    (void)snap.annunciations.acknowledgeAnnunciation(AnnunciationType::OCCLUSION_DETECTED);
    mEventDispatcher.dispatch(snap);
    mHmiService.flushWork();
    const HmiState afterFirstAck = mHmiService.getState();
    EXPECT_TRUE(afterFirstAck.isAnnunciationAcknowledged(AnnunciationType::OCCLUSION_DETECTED));
    ASSERT_TRUE(afterFirstAck.highestUnacknowledgedAlarm().has_value());
    EXPECT_EQ(afterFirstAck.highestUnacknowledgedAlarm()->type, AnnunciationType::BATTERY_LOW);
    EXPECT_EQ(afterFirstAck.unacknowledgedAlarmCount(), 2U);

    // Acknowledge remaining -> TBR_OVER (one-shot INFO) clears completely; persistent faults remain active until
    // cleared
    (void)snap.annunciations.acknowledgeAnnunciation(AnnunciationType::BATTERY_LOW);
    (void)snap.annunciations.acknowledgeAnnunciation(AnnunciationType::TBR_OVER);
    mEventDispatcher.dispatch(snap);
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
    snap.annunciations.updateAnnunciation(AnnunciationType::OCCLUSION_DETECTED, true);
    snap.annunciations.updateAnnunciation(AnnunciationType::OCCLUSION_DETECTED, false);
    mEventDispatcher.dispatch(snap);
    mHmiService.flushWork();
    const HmiState rearmed = mHmiService.getState();
    EXPECT_FALSE(rearmed.isAnnunciationAcknowledged(AnnunciationType::OCCLUSION_DETECTED));
    ASSERT_TRUE(rearmed.highestUnacknowledgedAlarm().has_value());
    EXPECT_EQ(rearmed.highestUnacknowledgedAlarm()->type, AnnunciationType::OCCLUSION_DETECTED);
}

TEST_F(HmiServiceTest, therapySnapshotUpdate_Should_UpdateReservoirAndPrimedFields)
{
    // Arrange
    PumpTherapySnapshot snap{};
    snap.reservoirAttached = true;
    snap.reservoirLevelKnown = true;
    snap.reservoirLevelUnits = 142.5f;
    snap.primed = true;

    // Act
    mEventDispatcher.dispatch(snap);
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
    PumpTherapySnapshot batteryEmpty = healthy;
    batteryEmpty.annunciations.updateAnnunciation(AnnunciationType::BATTERY_EMPTY, false);
    mEventDispatcher.dispatch(batteryEmpty);
    mHmiService.flushWork();
    EXPECT_TRUE(mHmiService.getState().isBolusBlocked());

    (void)batteryEmpty.annunciations.acknowledgeAnnunciation(AnnunciationType::BATTERY_EMPTY);
    mEventDispatcher.dispatch(batteryEmpty);
    mHmiService.flushWork();
    EXPECT_TRUE(mHmiService.getState().isBolusBlocked());

    // Act — BATTERY_EMPTY clears -> eligible again
    mEventDispatcher.dispatch(healthy);
    mHmiService.flushWork();
    EXPECT_FALSE(mHmiService.getState().isBolusBlocked());
}

TEST_F(HmiServiceTest, recoveryAndChimeCallbacks_Should_DispatchClassCEvents)
{
    // Arrange
    int occlusionClearCount = 0;
    int hardwareClearCount = 0;
    int magneticClearCount = 0;
    std::vector<AlarmAcknowledge> acks;
    std::vector<HmiAudioRequest> chimes;
    mEventDispatcher.subscribe<ClearOcclusionFault>([&](const ClearOcclusionFault &) { ++occlusionClearCount; });
    mEventDispatcher.subscribe<ClearHardwareFault>([&](const ClearHardwareFault &) { ++hardwareClearCount; });
    mEventDispatcher.subscribe<ClearMagneticFault>([&](const ClearMagneticFault &) { ++magneticClearCount; });
    mEventDispatcher.subscribe<AlarmAcknowledge>([&](const AlarmAcknowledge &a) { acks.push_back(a); });
    mEventDispatcher.subscribe<HmiAudioRequest>([&](const HmiAudioRequest &r) { chimes.push_back(r); });

    // Act
    auto &cb = static_cast<IHmiCallback &>(mHmiService);
    cb.clearOcclusionFaultRequest();
    cb.clearHardwareFaultRequest();
    cb.clearMagneticFaultRequest();
    cb.acknowledgeAlarm(AnnunciationType::OCCLUSION_DETECTED);
    cb.playChime(AudioTone::HMI_KEY_CLICK);

    // Assert
    EXPECT_EQ(occlusionClearCount, 1);
    EXPECT_EQ(hardwareClearCount, 1);
    EXPECT_EQ(magneticClearCount, 1);
    ASSERT_EQ(acks.size(), 1U);
    EXPECT_EQ(acks[0].annunciation, AnnunciationType::OCCLUSION_DETECTED);
    ASSERT_EQ(chimes.size(), 1U);
    EXPECT_EQ(chimes[0].tone, AudioTone::HMI_KEY_CLICK);
}

TEST_F(HmiServiceTest, alarmPolicy_Should_MapMagneticInterferenceAndFaultMetadata)
{
    // Act
    const AlarmMetadata warning = hmi_policy::getAlarmMetadata(AnnunciationType::MAGNETIC_INTERFERENCE);
    const AlarmMetadata fault = hmi_policy::getAlarmMetadata(AnnunciationType::MAGNETIC_FAULT);
    const RejectionMessage rej = hmi_policy::getRejectionMessage(SafetyRejectReason::MAGNETIC_INTERFERENCE);

    // Assert
    EXPECT_EQ(warning.severity, AlarmSeverity::WARNING);
    EXPECT_STREQ(warning.title, "Magnetic Interference");
    EXPECT_EQ(fault.severity, AlarmSeverity::CRITICAL);
    EXPECT_STREQ(fault.title, "Magnetic Fault");
    EXPECT_STREQ(rej.title, "Magnetic Field");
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
    cb.basalProfileUpdateRequest(profile, 2U, 123U);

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
    EXPECT_EQ(profileUpdates[0].templateNumber, 2U);
    EXPECT_EQ(profileUpdates[0].expectedRevision, 123U);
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

TEST_F(HmiServiceTest, completedBolusProgress_Should_PlaySuccessChimeOnlyWhenFullAndUnmuted)
{
    // Arrange
    std::vector<AudioTone> tones;
    mEventDispatcher.subscribe<HmiAudioRequest>([&](const HmiAudioRequest &req) { tones.push_back(req.tone); });

    // Act — full user bolus completion triggers HMI_SUCCESS
    mEventDispatcher.dispatch(BolusProgressUpdate{2.0f, 1700000000, 2.0f, 1700000030, true, DeliveryKind::BOLUS});
    // Partial (canceled) user bolus and basal micro-bolus must not trigger HMI_SUCCESS
    mEventDispatcher.dispatch(BolusProgressUpdate{2.0f, 1700000100, 0.75f, 1700000120, true, DeliveryKind::BOLUS});
    mEventDispatcher.dispatch(BolusProgressUpdate{0.05f, 1700000200, 0.05f, 1700000205, true, DeliveryKind::BASAL});
    // Muted full bolus must not trigger chime
    static_cast<IHmiCallback &>(mHmiService).setHmiChimesMuted(true);
    mEventDispatcher.dispatch(BolusProgressUpdate{1.0f, 1700000300, 1.0f, 1700000315, true, DeliveryKind::BOLUS});
    mHmiService.flushWork();

    // Assert
    ASSERT_EQ(tones.size(), 1U);
    EXPECT_EQ(tones[0], AudioTone::HMI_SUCCESS);
}

TEST_F(HmiServiceTest, pairingSucceeded_Should_PlaySuccessChime)
{
    // Arrange
    std::vector<AudioTone> tones;
    mEventDispatcher.subscribe<HmiAudioRequest>([&](const HmiAudioRequest &req) { tones.push_back(req.tone); });

    // Act
    mEventDispatcher.dispatch<BtPairingStateChanged>({BtPairingState::OPEN, nullptr, 120U, false});
    mEventDispatcher.dispatch<BtPairingStateChanged>({BtPairingState::FAILED, nullptr, 0U, false});
    mEventDispatcher.dispatch<BtPairingStateChanged>({BtPairingState::SUCCEEDED, nullptr, 0U, true});
    mHmiService.flushWork();

    // Assert
    ASSERT_EQ(tones.size(), 1U);
    EXPECT_EQ(tones[0], AudioTone::HMI_SUCCESS);
}

TEST_F(HmiServiceTest, subscribeEvents_Should_KeepPumpSubscriptions_When_BluetoothSubscriptionFails)
{
    // Arrange — fill all BtPassKeyConfirmRequest listener slots on a local dispatcher
    EventDispatcher fullDispatcher;
    bool slotFilled = true;
    for (int i = 0; i < 8; ++i)
    {
        slotFilled = fullDispatcher.subscribe<BtPassKeyConfirmRequest>([](const BtPassKeyConfirmRequest &) {});
        ASSERT_TRUE(slotFilled);
    }
    NiceMock<MockHmiDevice> localMock;
    HmiService localService(fullDispatcher, localMock);

    PumpTherapySnapshot snap{};
    snap.therapyStopped = true;
    snap.annunciations.updateAnnunciation(AnnunciationType::BATTERY_EMPTY, false);

    // Act
    fullDispatcher.dispatch(snap);
    localService.flushWork();
    const HmiState state = localService.getState();

    // Assert
    EXPECT_TRUE(state.hasPumpState);
    EXPECT_TRUE(state.pump.therapyStopped);
    EXPECT_TRUE(state.hasAnnunciation(AnnunciationType::BATTERY_EMPTY));
}

TEST(HmiServiceLifetimeTest, destructor_Should_StopWorkerThreadBeforeReleasingStorage)
{
    // Arrange
    k_tid_t workerThread = nullptr;
    {
        EventDispatcher dispatcher;
        NiceMock<MockHmiDevice> mockDevice;
        EXPECT_CALL(mockDevice, init()).WillOnce([&workerThread]() { workerThread = k_current_get(); });
        HmiService service(dispatcher, mockDevice);
        service.init();
        service.flushWork();
        ASSERT_NE(workerThread, nullptr);
    }

    // Assert — thread must already be stopped/joinable after ~HmiService() returns
    EXPECT_EQ(k_thread_join(workerThread, K_NO_WAIT), 0);
}

TEST_F(HmiServiceTest, basalTemplateRead_Should_ForwardOnlyMatchingScreenView)
{
    // Arrange
    BasalTemplateRead receivedRead{};
    ASSERT_TRUE(mEventDispatcher.subscribe<BasalTemplateRead>([&](const BasalTemplateRead &r) { receivedRead = r; }));
    BasalTemplateView delivered{};
    EXPECT_CALL(mMockHmiDevice, onBasalTemplateView(_)).WillOnce(SaveArg<0>(&delivered));

    // Act: request template 2, then dispatch a phone view, a stale screen view, and the matching view
    static_cast<IHmiCallback &>(mHmiService).basalTemplateReadRequest(2U);
    ASSERT_EQ(receivedRead.templateNumber, 2U);
    ASSERT_EQ(receivedRead.request.source, RequestSource::PUMP_SCREEN);

    BasalProfile profile{};
    profile.segmentCount = 1U;
    profile.segments[0] = BasalSegment{0U, 1.25f};
    mEventDispatcher.dispatch(
        BasalTemplateView{RequestId{RequestSource::PHONE, receivedRead.request.number}, 2U, true});
    mEventDispatcher.dispatch(BasalTemplateView{
        RequestId{RequestSource::PUMP_SCREEN, static_cast<uint16_t>(receivedRead.request.number + 1U)}, 2U, true});
    mEventDispatcher.dispatch(BasalTemplateView{receivedRead.request, 2U, true, SafetyRejectReason::NONE, 9U, profile});
    mHmiService.flushWork();

    // Assert
    EXPECT_TRUE(delivered.accepted);
    EXPECT_EQ(delivered.templateNumber, 2U);
    EXPECT_EQ(delivered.revision, 9U);
    EXPECT_FLOAT_EQ(delivered.profile.segments[0].rateUph, 1.25f);
}

TEST_F(HmiServiceTest, basalTemplateActivateAndReset_Should_DispatchScreenRequests)
{
    // Arrange
    BasalTemplateActivate receivedActivate{};
    BasalTemplateReset receivedReset{};
    int resetCount = 0;
    ASSERT_TRUE(mEventDispatcher.subscribe<BasalTemplateActivate>(
        [&](const BasalTemplateActivate &req) { receivedActivate = req; }));
    ASSERT_TRUE(mEventDispatcher.subscribe<BasalTemplateReset>([&](const BasalTemplateReset &req) {
        receivedReset = req;
        ++resetCount;
    }));

    // Act
    auto &cb = static_cast<IHmiCallback &>(mHmiService);
    cb.basalTemplateActivateRequest(2U, 11U);
    cb.basalTemplateResetRequest(0U, 12U); // Invalid slot must be ignored
    cb.basalTemplateResetRequest(3U, 12U);

    // Assert
    EXPECT_EQ(receivedActivate.templateNumber, 2U);
    EXPECT_EQ(receivedActivate.request.source, RequestSource::PUMP_SCREEN);
    EXPECT_EQ(receivedActivate.expectedRevision, 11U);
    EXPECT_EQ(resetCount, 1);
    EXPECT_EQ(receivedReset.templateMask, BasalProfileTemplates::maskFor(3U));
    EXPECT_EQ(receivedReset.request.source, RequestSource::PUMP_SCREEN);
    EXPECT_EQ(receivedReset.expectedRevision, 12U);
}
