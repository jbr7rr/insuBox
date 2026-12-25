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
            primed.primed = true;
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

TEST_F(PumpServiceTest, BlocksBolusUntilAttachedAndPrimedThenDeliversWithoutDoubleSubtractingReservoir)
{
    mDispatcher.dispatch(BolusRequest{2.0f, mClock.now()});
    ASSERT_EQ(mRejections.size(), 1U);
    EXPECT_EQ(mRejections[0].reason, SafetyRejectReason::RESERVOIR_DETACHED);

    makePumpReady(120.0f);

    EXPECT_CALL(mMockDevice, onBolusRequest(2.5f, mClock.now())).Times(1);
    mDispatcher.dispatch(BolusRequest{2.5f, mClock.now()});
    EXPECT_TRUE(mService.getDeliveryLedger().hasPendingReconciliation());

    // Second bolus while active is blocked (active mode mutex)
    mDispatcher.dispatch(BolusRequest{1.0f, mClock.now()});
    ASSERT_EQ(mRejections.size(), 2U);
    EXPECT_EQ(mRejections[1].reason, SafetyRejectReason::PUMP_BUSY);

    // Intermediate status update already decrements reservoir level to 118.0 U
    PumpStatus midStatus{};
    midStatus.reservoirLevel = SFloat(118.0f);
    mService.emitStatus(midStatus);

    mService.emitBolusProgress(BolusProgressUpdate{2.5f, mClock.now(), 1.0f, mClock.now() + 2, false});
    mService.emitBolusProgress(BolusProgressUpdate{2.5f, mClock.now(), 2.5f, mClock.now() + 5, true});

    EXPECT_FALSE(mService.getDeliveryLedger().hasPendingReconciliation());
    EXPECT_FLOAT_EQ(mService.getDeliveryLedger().getTotalConfirmedUnits(), 2.5f);
    // Final reservoir must be 120.0 - 2.5 = 117.5 U (NOT 118.0 - 2.5 = 115.5 U!)
    EXPECT_NEAR(mService.getSafetySupervisor().getReservoirLevelUnits(), 117.5f, 1e-2f);
    EXPECT_EQ(mService.getSafetySupervisor().getActiveMode(), PumpActiveMode::IDLE);
}

TEST_F(PumpServiceTest, AbortedPrimeDoesNotMarkPumpAsPrimed)
{
    PumpStatus attached{};
    attached.reservoirAttached = true;
    attached.reservoirLevel = SFloat(100.0f);
    attached.operationalState = OperationalState::STANDBY;
    mService.emitStatus(attached);

    EXPECT_CALL(mMockDevice, onPrimeRequest()).Times(1);
    mDispatcher.dispatch(PrimeRequest{});

    // Device stops prime and returns STANDBY with primed = false
    PumpStatus abortedPrime{};
    abortedPrime.operationalState = OperationalState::STANDBY;
    abortedPrime.primed = false;
    mService.emitStatus(abortedPrime);

    EXPECT_FALSE(mService.getSafetySupervisor().isPrimed());
    EXPECT_EQ(mService.getSafetySupervisor().getActiveMode(), PumpActiveMode::IDLE);

    mDispatcher.dispatch(BolusRequest{1.0f, mClock.now()});
    ASSERT_EQ(mRejections.size(), 1U);
    EXPECT_EQ(mRejections[0].reason, SafetyRejectReason::NOT_PRIMED);
}

TEST_F(PumpServiceTest, UsbConnectAbortsActiveBolusAndUnplugReAnchorsBasal)
{
    makePumpReady(100.0f);

    BasalProfile profile{};
    profile.segmentCount = 1U;
    profile.segments[0] = BasalSegment{0U, 1.2f};
    mDispatcher.dispatch(BasalProfileUpdate{profile});
    mService.tickBasal();

    // Start bolus, then plug in USB-C mid-bolus -> must abort active bolus immediately
    EXPECT_CALL(mMockDevice, onBolusRequest(2.0f, mClock.now())).Times(1);
    mDispatcher.dispatch(BolusRequest{2.0f, mClock.now()});

    EXPECT_CALL(mMockDevice, onStopBolusRequest()).Times(1);
    mDispatcher.dispatch(UsbConnectionStateChanged{true});
    mService.emitBolusProgress(BolusProgressUpdate{2.0f, mClock.now(), 0.5f, mClock.now() + 1, true});

    // New bolus blocked by USB wear interlock
    mDispatcher.dispatch(BolusRequest{1.0f, mClock.now()});
    ASSERT_EQ(mRejections.size(), 1U);
    EXPECT_EQ(mRejections[0].reason, SafetyRejectReason::USB_WEAR_INTERLOCK);

    // Spend 5 minutes charging, then unplug -> basal re-anchors with ZERO catch-up bolus
    mClock.advance(300);
    mDispatcher.dispatch(UsbConnectionStateChanged{false});
    mService.tickBasal(); // Anchor only, no onBolusRequest

    // Retract is still allowed
    EXPECT_CALL(mMockDevice, onRetractRequest()).Times(1);
    mDispatcher.dispatch(RetractRequest{});
    EXPECT_FALSE(mService.getSafetySupervisor().isPrimed());
}

TEST_F(PumpServiceTest, BasalCarriesOverDuringBusyBolusAndClampsOnLoweredLimit)
{
    makePumpReady(100.0f);

    BasalProfile profile{};
    profile.segmentCount = 1U;
    profile.segments[0] = BasalSegment{0U, 2.0f};
    mDispatcher.dispatch(BasalProfileUpdate{profile});
    mService.tickBasal();

    // Start a bolus so pump is BUSY when basal comes due
    EXPECT_CALL(mMockDevice, onBolusRequest(1.0f, mClock.now())).Times(1);
    mDispatcher.dispatch(BolusRequest{1.0f, mClock.now()});

    // Advance 3 minutes (2.0 U/h -> 0.10 U due) while bolus is active -> refunded, not dropped
    mClock.advance(180);
    mService.tickBasal();
    EXPECT_NEAR(mService.getBasalScheduler().getAccumulatedUnits(), 0.10f, 1e-4f);

    // Finish bolus -> next basal tick delivers carried-over basal
    mService.emitBolusProgress(BolusProgressUpdate{1.0f, mClock.now(), 1.0f, mClock.now() + 1, true});
    mClock.advance(60);
    EXPECT_CALL(mMockDevice, onBolusRequest(::testing::FloatNear(0.10f, 0.05f), mClock.now())).Times(1);
    mService.tickBasal();
    mService.emitBolusProgress(BolusProgressUpdate{0.10f, mClock.now(), 0.10f, mClock.now() + 1, true});

    // Start 2.0 U/h TBR, then lower maxBasalRateUph to 1.0 U/h -> clamps profile, cancels TBR, emits MAX_DELIVERY
    mDispatcher.dispatch(TempBasalRequest{2.0f, 30U, mClock.now()});
    EXPECT_TRUE(mService.getBasalScheduler().getTempBasalRate().active);

    SafetyLimits tight{};
    tight.maxBasalRateUph = 1.0f;
    mDispatcher.dispatch(SafetyLimitsUpdate{tight});
    EXPECT_FALSE(mService.getBasalScheduler().getTempBasalRate().active);
    EXPECT_FLOAT_EQ(mService.getBasalScheduler().getProfile().segments[0].rateUph, 1.0f);

    bool sawMaxDelivery = false;
    for (const auto &ann : mAnnunciations)
    {
        if (ann.annunciation == AnnunciationType::MAX_DELIVERY)
        {
            sawMaxDelivery = true;
        }
    }
    EXPECT_TRUE(sawMaxDelivery);
}

TEST_F(PumpServiceTest, ClockJumpAcknowledgeClearsLatch)
{
    makePumpReady(100.0f);
    EXPECT_CALL(mMockDevice, onBolusRequest(1.0f, mClock.now())).Times(1);
    mDispatcher.dispatch(BolusRequest{1.0f, mClock.now()});
    mService.emitBolusProgress(BolusProgressUpdate{1.0f, mClock.now(), 1.0f, mClock.now() + 1, true});

    mClock.jumpWallClock(3600);
    mDispatcher.dispatch(BolusRequest{1.0f, mClock.now()});
    EXPECT_TRUE(mService.getSafetySupervisor().isClockJumpLatched());

    mDispatcher.dispatch(ClockJumpAcknowledge{});
    EXPECT_FALSE(mService.getSafetySupervisor().isClockJumpLatched());

    EXPECT_CALL(mMockDevice, onBolusRequest(1.0f, mClock.now())).Times(1);
    mDispatcher.dispatch(BolusRequest{1.0f, mClock.now()});
}

TEST(PumpServiceBrownoutTest, RebootMidBolusReconcilesAndBlocksUnsynced1970Clock)
{
    InMemoryStorage persistentStorage;
    FakeClock clock{1700006400 + 9 * 3600};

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
        st.primed = true;
        svc1.emitStatus(st);

        SafetyLimits limits{};
        limits.maxSingleBolusUnits = 6.0f;
        limits.maxHourlyDeliveryUnits = 8.0f;
        limits.maxIobUnits = 10.0f;
        disp1.dispatch(SafetyLimitsUpdate{limits});

        EXPECT_CALL(dev1, onBolusRequest(6.0f, clock.now())).Times(1);
        disp1.dispatch(BolusRequest{6.0f, clock.now()});
        svc1.emitBolusProgress(BolusProgressUpdate{6.0f, clock.now(), 1.0f, clock.now() + 2, false});
    }

    // Reboot with unsynced 1970 clock first (30 s after epoch)
    FakeClock postBootClock{30, 30};
    EventDispatcher disp2;
    StrictMock<MockPumpDevice> dev2;
    TestablePumpService svc2(disp2, dev2, persistentStorage, postBootClock);

    std::vector<PumpAnnunciationStatus> annunciations;
    std::vector<SafetyRejectionEvent> rejections;
    disp2.subscribe<PumpAnnunciationStatus>([&](const PumpAnnunciationStatus &a) { annunciations.push_back(a); });
    disp2.subscribe<SafetyRejectionEvent>([&](const SafetyRejectionEvent &r) { rejections.push_back(r); });

    EXPECT_CALL(dev2, init()).Times(1);
    svc2.init();
    ASSERT_TRUE(svc2.getDeliveryLedger().hasPendingReconciliation());

    PumpStatus postBootStatus{};
    postBootStatus.reservoirAttached = true;
    postBootStatus.reservoirLevel = SFloat(96.5f);
    postBootStatus.operationalState = OperationalState::READY;
    svc2.emitStatus(postBootStatus);

    EXPECT_FALSE(svc2.getDeliveryLedger().hasPendingReconciliation());
    EXPECT_NEAR(svc2.getDeliveryLedger().getTotalConfirmedUnits(), 3.5f, 1e-3f);

    // Unsynced 1970 clock MUST be rejected with CLOCK_JUMP so pre-reboot IOB/hourly cap is not bypassed
    disp2.dispatch(BolusRequest{1.0f, postBootClock.now()});
    ASSERT_EQ(rejections.size(), 1U);
    EXPECT_EQ(rejections[0].reason, SafetyRejectReason::CLOCK_JUMP);

    // Once clock syncs to real time, hourly cap (8.0 U - 3.5 U reconciled) rejects 5.0 U
    postBootClock.set(clock.now() + 30);
    disp2.dispatch(BolusRequest{5.0f, postBootClock.now()});
    ASSERT_EQ(rejections.size(), 2U);
    EXPECT_EQ(rejections[1].reason, SafetyRejectReason::EXCEEDS_MAX_HOURLY_DELIVERY);
}

TEST(PumpServiceDetachPersistenceTest, DetachedReservoirPersistsClearedPrimedStateAcrossReboot)
{
    InMemoryStorage storage;
    FakeClock clock{1700006400 + 8 * 3600};

    {
        EventDispatcher disp;
        StrictMock<MockPumpDevice> dev;
        TestablePumpService svc(disp, dev, storage, clock);
        EXPECT_CALL(dev, init()).Times(1);
        svc.init();

        PumpStatus st{};
        st.reservoirAttached = true;
        st.reservoirLevel = SFloat(100.0f);
        st.operationalState = OperationalState::STANDBY;
        svc.emitStatus(st);

        EXPECT_CALL(dev, onPrimeRequest()).Times(1);
        disp.dispatch(PrimeRequest{});
        st.operationalState = OperationalState::READY;
        st.primed = true;
        svc.emitStatus(st);
        ASSERT_TRUE(svc.getSafetySupervisor().isPrimed());

        // Detach reservoir -> must persist primed=false to storage immediately
        PumpStatus detached{};
        detached.reservoirAttached = false;
        svc.emitStatus(detached);
        ASSERT_FALSE(svc.getSafetySupervisor().isPrimed());
    }

    // Reboot: primed MUST still be false even if reservoir is now attached
    EventDispatcher disp2;
    StrictMock<MockPumpDevice> dev2;
    TestablePumpService svc2(disp2, dev2, storage, clock);
    EXPECT_CALL(dev2, init()).Times(1);
    svc2.init();
    EXPECT_FALSE(svc2.getSafetySupervisor().isPrimed());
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

    std::vector<SafetyRejectionEvent> rejections;
    disp.subscribe<SafetyRejectionEvent>([&](const SafetyRejectionEvent &r) { rejections.push_back(r); });
    disp.dispatch(PrimeRequest{});
    disp.dispatch(RetractRequest{});
    ASSERT_EQ(rejections.size(), 2U);
    EXPECT_EQ(rejections[0].reason, SafetyRejectReason::FAULT_LOCKOUT);
    EXPECT_EQ(rejections[1].reason, SafetyRejectReason::FAULT_LOCKOUT);
}
