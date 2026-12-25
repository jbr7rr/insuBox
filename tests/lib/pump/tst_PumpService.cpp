#include "mocks/FakeClock.h"
#include "mocks/InMemoryStorage.h"
#include "mocks/MockPumpDevice.h"
#include <gtest/gtest.h>
#include <pump/PumpService.h>

#include <vector>

using ::testing::_;
using ::testing::StrictMock;

namespace
{
    class TestablePumpService : public PumpService
    {
    public:
        using PumpService::PumpService;

        void emitStatus(const PumpStatus &status)
        {
            pumpStatusUpdate(status);
        }
        void emitBolusProgress(const BolusProgressUpdate &update)
        {
            bolusProgressUpdate(update);
        }
    };

    class PumpServiceTest : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            EXPECT_CALL(mMockDevice, init()).Times(1);
            mService.init();

            mDispatcher.subscribe<SafetyRejectionEvent>(
                [this](const SafetyRejectionEvent &ev) { mRejections.push_back(ev); });
            mDispatcher.subscribe<PumpAnnunciationStatus>(
                [this](const PumpAnnunciationStatus &ann) { mAnnunciations.push_back(ann); });
        }

        void makePumpReady(float reservoirUnits = 150.0f)
        {
            PumpStatus attached{};
            attached.reservoirAttached = true;
            attached.reservoirLevel = SFloat(reservoirUnits);
            attached.operationalState = OperationalState::STANDBY;
            mService.emitStatus(attached);

            EXPECT_CALL(mMockDevice, onPrimeRequest()).Times(1);
            mDispatcher.dispatch(PrimeRequest{});

            PumpStatus primed{};
            primed.reservoirAttached = true;
            primed.reservoirLevel = SFloat(reservoirUnits);
            primed.operationalState = OperationalState::READY;
            mService.emitStatus(primed);
        }

        EventDispatcher mDispatcher;
        StrictMock<MockPumpDevice> mMockDevice;
        InMemoryStorage mStorage;
        FakeClock mClock{1700006400 + 8 * 3600}; // 08:00 UTC
        TestablePumpService mService{mDispatcher, mMockDevice, mStorage, mClock};
        std::vector<SafetyRejectionEvent> mRejections;
        std::vector<PumpAnnunciationStatus> mAnnunciations;
    };
} // namespace

TEST_F(PumpServiceTest, BlocksBolusUntilAttachedAndPrimedThenDeliversAndCommitsLedger)
{
    // Before prime/attach: bolus is blocked and IPumpDevice is never called
    mDispatcher.dispatch(BolusRequest{2.0f, mClock.now()});
    ASSERT_EQ(mRejections.size(), 1U);
    EXPECT_EQ(mRejections[0].reason, SafetyRejectReason::RESERVOIR_DETACHED);

    makePumpReady(120.0f);

    // Valid bolus is forwarded to IPumpDevice and recorded in-flight
    EXPECT_CALL(mMockDevice, onBolusRequest(2.5f, mClock.now())).Times(1);
    mDispatcher.dispatch(BolusRequest{2.5f, mClock.now()});
    EXPECT_TRUE(mService.getDeliveryLedger().hasPendingReconciliation());

    // Second bolus while active is blocked (active mode mutex)
    mDispatcher.dispatch(BolusRequest{1.0f, mClock.now()});
    ASSERT_EQ(mRejections.size(), 2U);
    EXPECT_EQ(mRejections[1].reason, SafetyRejectReason::PUMP_BUSY);

    // Progress + completion commits ledger and returns to IDLE
    mService.emitBolusProgress(BolusProgressUpdate{2.5f, mClock.now(), 1.0f, mClock.now() + 2, false});
    mService.emitBolusProgress(BolusProgressUpdate{2.5f, mClock.now(), 2.5f, mClock.now() + 5, true});

    EXPECT_FALSE(mService.getDeliveryLedger().hasPendingReconciliation());
    EXPECT_FLOAT_EQ(mService.getDeliveryLedger().getTotalConfirmedUnits(), 2.5f);
    EXPECT_EQ(mService.getSafetySupervisor().getActiveMode(), PumpActiveMode::IDLE);
}

TEST_F(PumpServiceTest, StopBolusAlwaysForwardedEvenUnderUsbInterlock)
{
    makePumpReady(100.0f);
    mDispatcher.dispatch(UsbConnectionStateChanged{true});

    // Bolus blocked by USB wear interlock
    mDispatcher.dispatch(BolusRequest{1.0f, mClock.now()});
    ASSERT_EQ(mRejections.size(), 1U);
    EXPECT_EQ(mRejections[0].reason, SafetyRejectReason::USB_WEAR_INTERLOCK);

    // Stop is always allowed
    EXPECT_CALL(mMockDevice, onStopBolusRequest()).Times(1);
    mDispatcher.dispatch(StopBolus{});

    // Retract is allowed and clears primed state
    EXPECT_CALL(mMockDevice, onRetractRequest()).Times(1);
    mDispatcher.dispatch(RetractRequest{});
    EXPECT_FALSE(mService.getSafetySupervisor().isPrimed());
}

TEST_F(PumpServiceTest, BasalProfileAndTbrDriveMicroBolusesThroughSafetySupervisor)
{
    makePumpReady(100.0f);

    BasalProfile profile{};
    profile.segmentCount = 1U;
    profile.segments[0] = BasalSegment{0U, 1.2f};
    mDispatcher.dispatch(BasalProfileUpdate{profile});

    // First tick anchors
    mService.tickBasal();

    // Advance 3 minutes -> 0.06 U accumulated -> delivers 0.05 U micro-bolus
    mClock.advance(180);
    EXPECT_CALL(mMockDevice, onBolusRequest(::testing::FloatNear(0.05f, 1e-4f), mClock.now())).Times(1);
    mService.tickBasal();

    // Complete micro-bolus
    mService.emitBolusProgress(BolusProgressUpdate{0.05f, mClock.now(), 0.05f, mClock.now() + 1, true});
    EXPECT_NEAR(mService.getDeliveryLedger().getTotalConfirmedUnits(), 0.05f, 1e-4f);

    // Start valid absolute TBR and then cancel it
    mDispatcher.dispatch(TempBasalRequest{2.0f, 30U, false, 100U, mClock.now()});
    EXPECT_TRUE(mService.getBasalScheduler().getTempBasalRate().active);

    mDispatcher.dispatch(CancelTempBasal{});
    EXPECT_FALSE(mService.getBasalScheduler().getTempBasalRate().active);
}

TEST_F(PumpServiceTest, SafetyLimitsUpdateEnforcedAndPersisted)
{
    makePumpReady(100.0f);

    SafetyLimits tight{};
    tight.maxSingleBolusUnits = 3.0f;
    tight.maxBasalRateUph = 2.0f;
    tight.maxHourlyDeliveryUnits = 6.0f;
    tight.maxIobUnits = 8.0f;
    mDispatcher.dispatch(SafetyLimitsUpdate{tight});

    // Bolus above new 3.0 U limit is rejected
    mDispatcher.dispatch(BolusRequest{3.5f, mClock.now()});
    ASSERT_EQ(mRejections.size(), 1U);
    EXPECT_EQ(mRejections[0].reason, SafetyRejectReason::EXCEEDS_MAX_SINGLE_BOLUS);

    // Invalid limits update rejected without overwriting
    SafetyLimits invalid{};
    invalid.maxSingleBolusUnits = 999.0f;
    mDispatcher.dispatch(SafetyLimitsUpdate{invalid});
    ASSERT_EQ(mRejections.size(), 2U);
    EXPECT_EQ(mRejections[1].reason, SafetyRejectReason::INVALID_INPUT);
    EXPECT_FLOAT_EQ(mService.getSafetySupervisor().getLimits().maxSingleBolusUnits, 3.0f);
}

TEST(PumpServiceBrownoutTest, RebootMidBolusReconcilesHallPositionWithZeroSilentRedelivery)
{
    InMemoryStorage persistentStorage;
    FakeClock clock{1700006400 + 9 * 3600};

    // Session 1: start a 6.0 U bolus from 100.0 U reservoir, then lose power mid-bolus
    {
        EventDispatcher disp1;
        StrictMock<MockPumpDevice> dev1;
        TestablePumpService svc1(disp1, dev1, persistentStorage, clock);
        EXPECT_CALL(dev1, init()).Times(1);
        svc1.init();

        PumpStatus st{};
        st.reservoirAttached = true;
        st.reservoirLevel = SFloat(100.0f);
        st.operationalState = OperationalState::STANDBY;
        svc1.emitStatus(st);

        EXPECT_CALL(dev1, onPrimeRequest()).Times(1);
        disp1.dispatch(PrimeRequest{});
        st.operationalState = OperationalState::READY;
        svc1.emitStatus(st);

        // Configure tight hourly limit (8.0 U) so we verify reconciled insulin counts against cap
        SafetyLimits limits{};
        limits.maxSingleBolusUnits = 6.0f;
        limits.maxHourlyDeliveryUnits = 8.0f;
        limits.maxIobUnits = 10.0f;
        disp1.dispatch(SafetyLimitsUpdate{limits});

        EXPECT_CALL(dev1, onBolusRequest(6.0f, clock.now())).Times(1);
        disp1.dispatch(BolusRequest{6.0f, clock.now()});
        svc1.emitBolusProgress(BolusProgressUpdate{6.0f, clock.now(), 1.0f, clock.now() + 2, false});
        // Power lost here! Physically 3.5 U left the reservoir (Hall now measures 96.5 U).
    }

    // Session 2: MCU reboots with same persistent storage
    clock.advance(20);
    EventDispatcher disp2;
    StrictMock<MockPumpDevice> dev2;
    TestablePumpService svc2(disp2, dev2, persistentStorage, clock);

    std::vector<PumpAnnunciationStatus> annunciations;
    std::vector<SafetyRejectionEvent> rejections;
    disp2.subscribe<PumpAnnunciationStatus>([&](const PumpAnnunciationStatus &a) { annunciations.push_back(a); });
    disp2.subscribe<SafetyRejectionEvent>([&](const SafetyRejectionEvent &r) { rejections.push_back(r); });

    // Crucial: dev2.onBolusRequest MUST NOT be called on reboot (StrictMock enforces zero silent redelivery)
    EXPECT_CALL(dev2, init()).Times(1);
    svc2.init();
    ASSERT_TRUE(svc2.getDeliveryLedger().hasPendingReconciliation());

    // First PumpStatus reports Hall-measured reservoir = 96.5 U -> reconciles 3.5 U delivered
    PumpStatus postBootStatus{};
    postBootStatus.reservoirAttached = true;
    postBootStatus.reservoirLevel = SFloat(96.5f);
    postBootStatus.operationalState = OperationalState::READY;
    svc2.emitStatus(postBootStatus);

    EXPECT_FALSE(svc2.getDeliveryLedger().hasPendingReconciliation());
    EXPECT_NEAR(svc2.getDeliveryLedger().getTotalConfirmedUnits(), 3.5f, 1e-3f);
    ASSERT_FALSE(annunciations.empty());
    EXPECT_EQ(annunciations.front().annunciation, AnnunciationType::SYSTEM_ISSUE);

    // Hourly cap is 8.0 U and 3.5 U was reconciled -> requesting 5.0 U must be rejected!
    disp2.dispatch(BolusRequest{5.0f, clock.now()});
    ASSERT_EQ(rejections.size(), 1U);
    EXPECT_EQ(rejections[0].reason, SafetyRejectReason::EXCEEDS_MAX_HOURLY_DELIVERY);
}

TEST_F(PumpServiceTest, HandlesStorageFailuresAndRejectedRequestsGracefully)
{
    makePumpReady(100.0f);

    // Storage write failure blocks bolus actuation
    mStorage.setFailNextWrite(true);
    mDispatcher.dispatch(BolusRequest{1.0f, mClock.now()});
    ASSERT_EQ(mRejections.size(), 1U);
    EXPECT_EQ(mRejections[0].reason, SafetyRejectReason::STORAGE_ERROR);

    // Rejected BasalProfileUpdate (rate exceeds limit) and storage failure
    BasalProfile tooHigh{};
    tooHigh.segmentCount = 1U;
    tooHigh.segments[0] = BasalSegment{0U, 10.0f};
    mDispatcher.dispatch(BasalProfileUpdate{tooHigh});
    ASSERT_EQ(mRejections.size(), 2U);
    EXPECT_EQ(mRejections[1].reason, SafetyRejectReason::EXCEEDS_MAX_BASAL_RATE);

    BasalProfile valid{};
    valid.segmentCount = 1U;
    valid.segments[0] = BasalSegment{0U, 1.0f};
    mStorage.setFailNextWrite(true);
    mDispatcher.dispatch(BasalProfileUpdate{valid});
    ASSERT_EQ(mRejections.size(), 3U);
    EXPECT_EQ(mRejections[2].reason, SafetyRejectReason::STORAGE_ERROR);

    // Storage failure on SafetyLimitsUpdate
    mStorage.setFailNextWrite(true);
    mDispatcher.dispatch(SafetyLimitsUpdate{SafetyLimits{}});
    ASSERT_EQ(mRejections.size(), 4U);
    EXPECT_EQ(mRejections[3].reason, SafetyRejectReason::STORAGE_ERROR);

    // Rejected TempBasalRequest
    mDispatcher.dispatch(TempBasalRequest{10.0f, 30U, false, 100U, mClock.now()});
    ASSERT_EQ(mRejections.size(), 5U);
    EXPECT_EQ(mRejections[4].reason, SafetyRejectReason::EXCEEDS_MAX_BASAL_RATE);

    // Percentage TBR + expiry annunciation on tickBasal
    mDispatcher.dispatch(BasalProfileUpdate{valid});
    mService.tickBasal();
    mDispatcher.dispatch(TempBasalRequest{0.0f, 1U, true, 150U, mClock.now()});
    mClock.advance(60);
    mService.tickBasal();

    // Clock jump on tickBasal emits DATE_TIME_ISSUE
    mClock.advance(3600);
    mService.tickBasal();
    bool sawDateTimeIssue = false;
    bool sawTbrOver = false;
    for (const auto &ann : mAnnunciations)
    {
        if (ann.annunciation == AnnunciationType::DATE_TIME_ISSUE)
        {
            sawDateTimeIssue = true;
        }
        if (ann.annunciation == AnnunciationType::TBR_OVER)
        {
            sawTbrOver = true;
        }
    }
    EXPECT_TRUE(sawTbrOver);
    EXPECT_TRUE(sawDateTimeIssue);

    // Retract followed by STANDBY returns mode to IDLE
    EXPECT_CALL(mMockDevice, onRetractRequest()).Times(1);
    mDispatcher.dispatch(RetractRequest{});
    EXPECT_EQ(mService.getSafetySupervisor().getActiveMode(), PumpActiveMode::RETRACTING);
    PumpStatus standby{};
    standby.operationalState = OperationalState::STANDBY;
    mService.emitStatus(standby);
    EXPECT_EQ(mService.getSafetySupervisor().getActiveMode(), PumpActiveMode::IDLE);
}

TEST(PumpServiceInitFailureTest, StorageInitFailureLatchesFaultLockout)
{
    EventDispatcher disp;
    StrictMock<MockPumpDevice> dev;
    InMemoryStorage failingStorage;
    failingStorage.setFailInit(true);
    FakeClock clock{1700006400};

    TestablePumpService svc(disp, dev, failingStorage, clock);
    EXPECT_CALL(dev, init()).Times(1);
    svc.init();
    EXPECT_TRUE(svc.getSafetySupervisor().isFaulted());

    // Prime and retract are rejected in FAULT_LOCKOUT
    std::vector<SafetyRejectionEvent> rejections;
    disp.subscribe<SafetyRejectionEvent>([&](const SafetyRejectionEvent &r) { rejections.push_back(r); });
    disp.dispatch(PrimeRequest{});
    disp.dispatch(RetractRequest{});
    ASSERT_EQ(rejections.size(), 2U);
    EXPECT_EQ(rejections[0].reason, SafetyRejectReason::FAULT_LOCKOUT);
    EXPECT_EQ(rejections[1].reason, SafetyRejectReason::FAULT_LOCKOUT);
}
