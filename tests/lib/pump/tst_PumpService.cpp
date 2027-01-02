#include "mocks/FakeClock.h"
#include "mocks/InMemoryStorage.h"
#include "mocks/MockPumpDevice.h"
#include "mocks/TestTimeZone.h"
#include <gtest/gtest.h>
#include <pump/ActiveAnnunciations.h>
#include <pump/PumpService.h>
#include <pump/VirtualPumpDevice.h>
#include <utils/ZmsStorage.h>
#include <zephyr/kernel.h>
#include <zephyr/kvss/zms.h>
#include <zephyr/settings/settings.h>

#include <algorithm>
#include <optional>
#include <vector>

using ::testing::_;
using ::testing::StrictMock;

static_assert(sizeof(PumpTherapySnapshot) <= 768U,
              "Therapy snapshots must carry one active profile, not the complete template store");

namespace
{
    class TestablePumpService : public PumpService
    {
    public:
        using PumpService::COMMAND_QUEUE_DEPTH;
        using PumpService::PumpService;

        void emitStatus(const PumpStatus &status)
        {
            pumpStatusUpdate(status);
        }
        void emitBolusProgress(const BolusProgressUpdate &update)
        {
            bolusProgressUpdate(update);
        }
        void emitCalibrationProgress(const CalibrationProgressUpdate &update)
        {
            calibrationProgressUpdate(update);
        }
        void emitHardwareFault(AnnunciationType fault)
        {
            hardwareFaultDetected(fault);
        }
    };

    void allowAudioCalls(MockPumpDevice &device)
    {
        EXPECT_CALL(device, playAudioTone(_)).Times(::testing::AnyNumber());
        EXPECT_CALL(device, stopAudioTone()).Times(::testing::AnyNumber());
        ON_CALL(device, checkMagneticField()).WillByDefault(::testing::Return(MagneticCheckResult::OK));
        EXPECT_CALL(device, checkMagneticField()).Times(::testing::AnyNumber());
    }

    class PumpServiceTest : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            allowAudioCalls(mMockDevice);
            EXPECT_CALL(mMockDevice, init()).Times(1);
            storeUtcTimeZone(mStorage);
            mService.init();
            mService.getSafetySupervisor().setCalibrated(true);

            mDispatcher.subscribe<SafetyRejectionEvent>(
                [this](const SafetyRejectionEvent &ev) { mRejections.push_back(ev); });
            mDispatcher.subscribe<PumpAnnunciationStatus>(
                [this](const PumpAnnunciationStatus &ann) { mAnnunciations.push_back(ann); });
        }

        template <typename EventT> void dispatchAndFlush(const EventT &event)
        {
            mDispatcher.dispatch(event);
            mService.flushCommands();
        }

        void makePumpReady(float reservoirUnits = 150.0f)
        {
            PumpStatus attached{};
            attached.reservoirAttached = true;
            attached.reservoirLevel = SFloat(reservoirUnits);
            attached.operationalState = OperationalState::STANDBY;
            attached.calibrated = true;
            mService.emitStatus(attached);

            EXPECT_CALL(mMockDevice, onPrimeRequest()).Times(1);
            dispatchAndFlush(PrimeRequest{});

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

TEST_F(PumpServiceTest, OffloadsEventsToDedicatedWorkqueueWhileStopRunsImmediately)
{
    // Arrange
    makePumpReady(120.0f);

    const k_tid_t callerThread = k_current_get();
    k_tid_t bolusThread = nullptr;
    k_tid_t stopThread = nullptr;

    EXPECT_CALL(mMockDevice, onBolusRequest(1.5f, mClock.now(), _)).WillOnce([&](float, time_t, uint32_t) {
        bolusThread = k_current_get();
    });

    // Act
    dispatchAndFlush(BolusRequest{1.5f, mClock.now()});

    // Assert
    EXPECT_NE(bolusThread, nullptr);
    EXPECT_NE(bolusThread, callerThread);

    // Arrange
    EXPECT_CALL(mMockDevice, onStopBolusRequest()).WillOnce([&]() { stopThread = k_current_get(); });

    // Act
    mDispatcher.dispatch(StopBolus{});

    // Assert
    EXPECT_EQ(stopThread, callerThread);
}

TEST_F(PumpServiceTest, StopDispatchedRightAfterQueuedBolusOrPrimeSupersedesQueuedCommand)
{
    // Arrange
    makePumpReady(120.0f);

    // Dispatch BolusRequest followed immediately by StopBolus before queue drains:
    // onBolusRequest MUST NOT be called (StrictMock verifies zero delivery), and BOLUS_CANCELED is emitted.
    EXPECT_CALL(mMockDevice, onStopBolusRequest()).Times(1);

    // Act
    mDispatcher.dispatch(BolusRequest{5.0f, mClock.now()});
    mDispatcher.dispatch(StopBolus{});
    mService.flushCommands();

    // Assert
    EXPECT_FALSE(mService.getDeliveryLedger().hasPendingReconciliation());
    EXPECT_EQ(mService.getSafetySupervisor().getActiveMode(), PumpActiveMode::IDLE);
    bool sawBolusCanceled = false;
    for (const auto &ann : mAnnunciations)
    {
        if (ann.annunciation == AnnunciationType::BOLUS_CANCELED)
        {
            sawBolusCanceled = true;
        }
    }
    EXPECT_TRUE(sawBolusCanceled);

    // Arrange
    // Also verify post-start re-check: if StopBolus fires during onBolusRequest(), a follow-up stop is sent
    EXPECT_CALL(mMockDevice, onBolusRequest(2.0f, mClock.now(), _)).WillOnce([&](float, time_t, uint32_t) {
        mDispatcher.dispatch(StopBolus{});
    });
    EXPECT_CALL(mMockDevice, onStopBolusRequest()).Times(2); // 1 immediate + 1 post-start follow-up

    // Act
    dispatchAndFlush(BolusRequest{2.0f, mClock.now()});
    mService.emitBolusProgress(BolusProgressUpdate{2.0f, mClock.now(), 0.0f, mClock.now() + 1, true});

    // Arrange
    // Same for queued PrimeRequest superseded by StopBolus: onPrimeRequest MUST NOT be called
    EXPECT_CALL(mMockDevice, onStopBolusRequest()).Times(1);

    // Act
    mDispatcher.dispatch(PrimeRequest{});
    mDispatcher.dispatch(StopBolus{});
    mService.flushCommands();

    // Assert
    EXPECT_EQ(mService.getSafetySupervisor().getActiveMode(), PumpActiveMode::IDLE);
}

TEST_F(PumpServiceTest, BlocksBolusUntilAttachedAndPrimedThenDeliversWithoutDoubleSubtractingReservoir)
{
    // Act
    dispatchAndFlush(BolusRequest{2.0f, mClock.now()});

    // Assert
    ASSERT_EQ(mRejections.size(), 1U);
    EXPECT_EQ(mRejections[0].reason, SafetyRejectReason::RESERVOIR_DETACHED);

    // Arrange
    makePumpReady(120.0f);
    EXPECT_CALL(mMockDevice, onBolusRequest(2.5f, mClock.now(), _)).Times(1);

    // Act
    dispatchAndFlush(BolusRequest{2.5f, mClock.now()});

    // Assert
    EXPECT_TRUE(mService.getDeliveryLedger().hasPendingReconciliation());

    // Act
    dispatchAndFlush(BolusRequest{1.0f, mClock.now()});

    // Assert
    ASSERT_EQ(mRejections.size(), 2U);
    EXPECT_EQ(mRejections[1].reason, SafetyRejectReason::PUMP_BUSY);

    // Act
    PumpStatus midStatus{};
    midStatus.reservoirLevel = SFloat(118.0f);
    mService.emitStatus(midStatus);

    mService.emitBolusProgress(BolusProgressUpdate{2.5f, mClock.now(), 1.0f, mClock.now() + 2, false});
    mService.emitBolusProgress(BolusProgressUpdate{2.5f, mClock.now(), 2.5f, mClock.now() + 5, true});

    // Assert
    EXPECT_FALSE(mService.getDeliveryLedger().hasPendingReconciliation());
    EXPECT_FLOAT_EQ(mService.getDeliveryLedger().getTotalConfirmedUnits(), 2.5f);
    EXPECT_NEAR(mService.getSafetySupervisor().getReservoirLevelUnits(), 117.5f, 1e-2f);
    EXPECT_EQ(mService.getSafetySupervisor().getActiveMode(), PumpActiveMode::IDLE);
}

TEST_F(PumpServiceTest, AbortedPrimeDoesNotMarkPumpAsPrimed)
{
    // Arrange
    PumpStatus attached{};
    attached.reservoirAttached = true;
    attached.reservoirLevel = SFloat(100.0f);
    attached.operationalState = OperationalState::STANDBY;
    mService.emitStatus(attached);

    EXPECT_CALL(mMockDevice, onPrimeRequest()).Times(1);
    dispatchAndFlush(PrimeRequest{});

    // Act
    PumpStatus abortedPrime{};
    abortedPrime.operationalState = OperationalState::STANDBY;
    abortedPrime.primed = false;
    mService.emitStatus(abortedPrime);

    // Assert
    EXPECT_FALSE(mService.getSafetySupervisor().isPrimed());
    EXPECT_EQ(mService.getSafetySupervisor().getActiveMode(), PumpActiveMode::IDLE);

    // Act
    dispatchAndFlush(BolusRequest{1.0f, mClock.now()});

    // Assert
    ASSERT_EQ(mRejections.size(), 1U);
    EXPECT_EQ(mRejections[0].reason, SafetyRejectReason::NOT_PRIMED);
}

TEST_F(PumpServiceTest, UsbConnectAbortsActiveBolusAndUnplugReAnchorsBasal)
{
    // Arrange
    makePumpReady(100.0f);

    BasalProfile profile{};
    profile.segmentCount = 1U;
    profile.segments[0] = BasalSegment{0U, 1.2f};
    dispatchAndFlush(BasalProfileUpdate{profile});
    mService.tickBasal();

    EXPECT_CALL(mMockDevice, onBolusRequest(2.0f, mClock.now(), _)).Times(1);
    dispatchAndFlush(BolusRequest{2.0f, mClock.now()});

    EXPECT_CALL(mMockDevice, onStopBolusRequest()).Times(1);

    // Act
    dispatchAndFlush(UsbConnectionStateChanged{true});
    mService.emitBolusProgress(BolusProgressUpdate{2.0f, mClock.now(), 0.5f, mClock.now() + 1, true});

    dispatchAndFlush(BolusRequest{1.0f, mClock.now()});

    // Assert
    ASSERT_EQ(mRejections.size(), 1U);
    EXPECT_EQ(mRejections[0].reason, SafetyRejectReason::USB_WEAR_INTERLOCK);

    // Act
    mClock.advance(300);
    dispatchAndFlush(UsbConnectionStateChanged{false});
    mService.tickBasal();

    EXPECT_CALL(mMockDevice, onRetractRequest()).Times(1);
    dispatchAndFlush(RetractRequest{});

    // Assert
    EXPECT_FALSE(mService.getSafetySupervisor().isPrimed());
}

TEST_F(PumpServiceTest, BasalCarriesOverDuringBusyBolusAndClampsOnLoweredLimit)
{
    // Arrange
    makePumpReady(100.0f);

    BasalProfile profile{};
    profile.segmentCount = 1U;
    profile.segments[0] = BasalSegment{0U, 2.0f};
    dispatchAndFlush(BasalProfileUpdate{profile});
    mService.tickBasal();

    EXPECT_CALL(mMockDevice, onBolusRequest(1.0f, mClock.now(), _)).Times(1);
    dispatchAndFlush(BolusRequest{1.0f, mClock.now()});

    // Act
    mClock.advance(180);
    mService.tickBasal();

    // Assert
    EXPECT_NEAR(mService.getBasalScheduler().getAccumulatedUnits(), 0.10f, 1e-4f);

    // Act
    mService.emitBolusProgress(BolusProgressUpdate{1.0f, mClock.now(), 1.0f, mClock.now() + 1, true});
    mClock.advance(60);
    EXPECT_CALL(mMockDevice, onBolusRequest(::testing::FloatNear(0.10f, 0.05f), mClock.now(), _)).Times(1);
    mService.tickBasal();
    mService.emitBolusProgress(BolusProgressUpdate{0.10f, mClock.now(), 0.10f, mClock.now() + 1, true});

    dispatchAndFlush(TempBasalRequest{2.0f, 30U, mClock.now()});

    // Assert
    EXPECT_TRUE(mService.getBasalScheduler().getTempBasalRate().active);

    // Act
    SafetyLimits tight{};
    tight.maxBasalRateUph = 1.0f;
    dispatchAndFlush(SafetyLimitsUpdate{tight});

    // Assert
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
    // Arrange
    makePumpReady(100.0f);
    EXPECT_CALL(mMockDevice, onBolusRequest(1.0f, mClock.now(), _)).Times(1);
    dispatchAndFlush(BolusRequest{1.0f, mClock.now()});
    mService.emitBolusProgress(BolusProgressUpdate{1.0f, mClock.now(), 1.0f, mClock.now() + 1, true});

    // Act
    mClock.jumpWallClock(3600);
    dispatchAndFlush(BolusRequest{1.0f, mClock.now()});

    // Assert
    EXPECT_TRUE(mService.getSafetySupervisor().isClockJumpLatched());

    // Act
    dispatchAndFlush(ClockJumpAcknowledge{});

    // Assert
    EXPECT_FALSE(mService.getSafetySupervisor().isClockJumpLatched());

    // Act & Assert
    EXPECT_CALL(mMockDevice, onBolusRequest(1.0f, mClock.now(), _)).Times(1);
    dispatchAndFlush(BolusRequest{1.0f, mClock.now()});
}

TEST(PumpServiceBrownoutTest, RebootMidBolusReconcilesAndBlocksUnsynced1970Clock)
{
    // Arrange
    InMemoryStorage persistentStorage;
    storeUtcTimeZone(persistentStorage);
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
        st.calibrated = true;
        svc1.emitStatus(st);

        EXPECT_CALL(dev1, onPrimeRequest()).Times(1);
        disp1.dispatch(PrimeRequest{});
        svc1.flushCommands();
        st.operationalState = OperationalState::READY;
        st.primed = true;
        svc1.emitStatus(st);

        SafetyLimits limits{};
        limits.maxSingleBolusUnits = 6.0f;
        limits.maxHourlyDeliveryUnits = 8.0f;
        disp1.dispatch(SafetyLimitsUpdate{limits});
        svc1.flushCommands();

        EXPECT_CALL(dev1, onBolusRequest(6.0f, clock.now(), _)).Times(1);
        disp1.dispatch(BolusRequest{6.0f, clock.now()});
        svc1.flushCommands();
        svc1.emitBolusProgress(BolusProgressUpdate{6.0f, clock.now(), 1.0f, clock.now() + 2, false});
    }

    FakeClock postBootClock{30, 30};
    EventDispatcher disp2;
    StrictMock<MockPumpDevice> dev2;
    TestablePumpService svc2(disp2, dev2, persistentStorage, postBootClock);

    std::vector<PumpAnnunciationStatus> annunciations;
    std::vector<SafetyRejectionEvent> rejections;
    disp2.subscribe<PumpAnnunciationStatus>([&](const PumpAnnunciationStatus &a) { annunciations.push_back(a); });
    disp2.subscribe<SafetyRejectionEvent>([&](const SafetyRejectionEvent &r) { rejections.push_back(r); });

    // Act
    allowAudioCalls(dev2);
    EXPECT_CALL(dev2, init()).Times(1);
    svc2.init();
    svc2.getSafetySupervisor().setCalibrated(true);

    // Assert
    ASSERT_TRUE(svc2.getDeliveryLedger().hasPendingReconciliation());

    // Act
    PumpStatus postBootStatus{};
    postBootStatus.reservoirAttached = true;
    postBootStatus.reservoirLevel = SFloat(96.5f);
    postBootStatus.operationalState = OperationalState::READY;
    postBootStatus.calibrated = true;
    svc2.emitStatus(postBootStatus);

    // Assert
    EXPECT_FALSE(svc2.getDeliveryLedger().hasPendingReconciliation());
    EXPECT_NEAR(svc2.getDeliveryLedger().getTotalConfirmedUnits(), 3.5f, 1e-3f);

    // Act
    disp2.dispatch(BolusRequest{1.0f, postBootClock.now()});
    svc2.flushCommands();

    // Assert
    ASSERT_EQ(rejections.size(), 1U);
    EXPECT_EQ(rejections[0].reason, SafetyRejectReason::CLOCK_JUMP);

    // Act
    postBootClock.set(clock.now() + 30);
    disp2.dispatch(BolusRequest{5.0f, postBootClock.now()});
    svc2.flushCommands();

    // Assert
    ASSERT_EQ(rejections.size(), 2U);
    EXPECT_EQ(rejections[1].reason, SafetyRejectReason::EXCEEDS_MAX_HOURLY_DELIVERY);
}

TEST(PumpServiceDetachPersistenceTest, DetachedReservoirPersistsClearedPrimedStateAcrossReboot)
{
    // Arrange
    InMemoryStorage storage;
    storeUtcTimeZone(storage);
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
        st.calibrated = true;
        svc.emitStatus(st);

        EXPECT_CALL(dev, onPrimeRequest()).Times(1);
        disp.dispatch(PrimeRequest{});
        svc.flushCommands();
        st.operationalState = OperationalState::READY;
        st.primed = true;
        svc.emitStatus(st);
        ASSERT_TRUE(svc.getSafetySupervisor().isPrimed());

        PumpStatus detached{};
        detached.reservoirAttached = false;
        svc.emitStatus(detached);
        ASSERT_FALSE(svc.getSafetySupervisor().isPrimed());
    }

    EventDispatcher disp2;
    StrictMock<MockPumpDevice> dev2;
    TestablePumpService svc2(disp2, dev2, storage, clock);
    EXPECT_CALL(dev2, init()).Times(1);

    // Act
    svc2.init();

    // Assert
    EXPECT_FALSE(svc2.getSafetySupervisor().isPrimed());
}

TEST(PumpServiceInitFailureTest, StorageInitFailureLatchesFaultLockout)
{
    // Arrange
    EventDispatcher disp;
    StrictMock<MockPumpDevice> dev;
    InMemoryStorage failingStorage;
    storeUtcTimeZone(failingStorage);
    failingStorage.setFailInit(true);
    FakeClock clock{1700006400};

    TestablePumpService svc(disp, dev, failingStorage, clock);
    allowAudioCalls(dev);
    EXPECT_CALL(dev, init()).Times(1);

    // Act
    svc.init();

    // Assert
    EXPECT_TRUE(svc.hasInitFailure());
    EXPECT_TRUE(svc.getSafetySupervisor().isFaulted());

    // Arrange
    std::vector<SafetyRejectionEvent> rejections;
    disp.subscribe<SafetyRejectionEvent>([&](const SafetyRejectionEvent &r) { rejections.push_back(r); });

    // Act
    disp.dispatch(PrimeRequest{});
    disp.dispatch(RetractRequest{});
    svc.flushCommands();

    // Assert
    ASSERT_EQ(rejections.size(), 2U);
    EXPECT_EQ(rejections[0].reason, SafetyRejectReason::FAULT_LOCKOUT);
    EXPECT_EQ(rejections[1].reason, SafetyRejectReason::FAULT_LOCKOUT);
}

TEST(PumpServiceStartupTest, RunsDeviceInitAndPublishesSnapshotOnWorkerBeforeReturning)
{
    // arrange
    EventDispatcher dispatcher;
    StrictMock<MockPumpDevice> device;
    InMemoryStorage storage;
    FakeClock clock{1700006400};
    TestablePumpService service(dispatcher, device, storage, clock);
    auto caller = k_current_get();
    k_tid_t worker = nullptr;
    bool snapshotPublished = false;
    allowAudioCalls(device);
    ASSERT_TRUE(dispatcher.subscribe<PumpTherapySnapshot>([&](const auto &) {
        EXPECT_NE(worker, nullptr);
        EXPECT_EQ(k_current_get(), worker);
        snapshotPublished = true;
    }));
    EXPECT_CALL(device, init()).WillOnce([&] { worker = k_current_get(); });

    // act
    service.init();

    // assert
    EXPECT_FALSE(service.hasInitFailure());
    EXPECT_NE(worker, caller);
    EXPECT_TRUE(snapshotPublished);
}

TEST(PumpServiceStartupTest, TimeoutCannotBeClearedByLateDeviceInitialization)
{
    // arrange
    EventDispatcher dispatcher;
    StrictMock<MockPumpDevice> device;
    InMemoryStorage storage;
    FakeClock clock{1700006400};
    k_sem releaseDevice{};
    k_sem_init(&releaseDevice, 0, 1);
    TestablePumpService service(dispatcher, device, storage, clock);
    allowAudioCalls(device);
    EXPECT_CALL(device, init()).WillOnce([&] { (void)k_sem_take(&releaseDevice, K_SECONDS(6)); });
    bool accepted = false;
    ASSERT_TRUE(dispatcher.subscribe<RequestAnswer>([&](const auto &answer) { accepted |= answer.accepted; }));

    // act: device returns after the caller has already timed out.
    service.init();
    EXPECT_TRUE(service.hasInitFailure());
    k_sem_give(&releaseDevice);
    service.flushCommands();
    dispatcher.dispatch(StorageFaultReset{});
    dispatcher.dispatch(ResumeTherapy{{RequestSource::PHONE, 1U}});
    service.flushCommands();

    // assert
    EXPECT_TRUE(service.hasInitFailure());
    EXPECT_TRUE(service.getSafetySupervisor().hasFault(FaultLockoutFlags::STORAGE));
    EXPECT_FALSE(accepted);
}

TEST(PumpServiceStartupTest, AnnunciationBaseUpdateDoesNotBlockWhenLedgerInitStallsPastTimeout)
{
    // arrange: stall storage::read() inside DeliveryLedger::init() while the worker holds mMutex.
    class BlockingReadStorage final : public IStorage
    {
    public:
        explicit BlockingReadStorage(k_sem &releaseSem) : mReleaseSem(releaseSem) {}

        int init() override
        {
            return mInner.init();
        }

        int read(uint32_t key, void *data, size_t maxLen, size_t &actualLen) override
        {
            if (!mBlockedOnce)
            {
                mBlockedOnce = true;
                (void)k_sem_take(&mReleaseSem, K_SECONDS(10));
            }
            return mInner.read(key, data, maxLen, actualLen);
        }

        int write(uint32_t key, const void *data, size_t len) override
        {
            return mInner.write(key, data, len);
        }

        int remove(uint32_t key) override
        {
            return mInner.remove(key);
        }

    private:
        InMemoryStorage mInner;
        k_sem &mReleaseSem;
        bool mBlockedOnce{false};
    };

    k_sem releaseRead{};
    k_sem_init(&releaseRead, 0, 1);
    BlockingReadStorage storage(releaseRead);
    EventDispatcher dispatcher;
    StrictMock<MockPumpDevice> device;
    FakeClock clock{1700006400};
    TestablePumpService service(dispatcher, device, storage, clock);
    allowAudioCalls(device);
    EXPECT_CALL(device, init()).Times(0);

    // act: init times out while the worker holds mMutex; dispatch AnnunciationIdBaseUpdated before releasing read.
    service.init();
    ASSERT_TRUE(service.hasInitFailure());
    dispatcher.dispatch(AnnunciationIdBaseUpdated{0x1234U});
    k_sem_give(&releaseRead);
    service.flushCommands();

    // assert: dispatch returned without deadlocking on mMutex and startup remains aborted.
    EXPECT_TRUE(service.hasInitFailure());
}

TEST(PumpServiceStartupTest, SubmissionFailureDoesNotInitializeDeviceOrAcceptTherapy)
{
    // arrange
    static K_THREAD_STACK_DEFINE(stack, 4096);
    static k_work_q queue{};
    k_work_queue_start(&queue, stack, K_THREAD_STACK_SIZEOF(stack), 5, nullptr);
    ASSERT_GE(k_work_queue_drain(&queue, true), 0);
    EventDispatcher dispatcher;
    StrictMock<MockPumpDevice> device;
    InMemoryStorage storage;
    FakeClock clock{1700006400};
    TestablePumpService service(dispatcher, device, storage, clock, queue);
    std::optional<RequestAnswer> reply;
    ASSERT_TRUE(dispatcher.subscribe<RequestAnswer>([&](const auto &answer) { reply = answer; }));
    EXPECT_CALL(device, init()).Times(0);

    // act
    service.init();
    dispatcher.dispatch(ResumeTherapy{{RequestSource::PHONE, 1U}});

    // assert
    EXPECT_TRUE(service.hasInitFailure());
    ASSERT_TRUE(reply.has_value());
    EXPECT_FALSE(reply->accepted);
    EXPECT_EQ(reply->reason, SafetyRejectReason::FAULT_LOCKOUT);
}

TEST(PumpServiceStartupTest, TherapyConfigWriteSucceedsWhenZmsNeedsGarbageCollection)
{
    // arrange: leave a profile above the next limit and less than one THERAPY_CONFIG record of free sector space.
    constexpr uint32_t fillerKey = StorageKey::MAX_APP_KEY - 1U;
    ZmsStorage storage;
    ASSERT_EQ(storage.init(), 0);
    {
        DeliveryLedger ledger(storage);
        ASSERT_EQ(ledger.init(), 0);
        BasalProfile profile{};
        profile.segmentCount = 1U;
        profile.segments[0] = {0U, 3.0f};
        ASSERT_EQ(ledger.saveBasalProfile(profile), 0);
    }
    void *rawFs = nullptr;
    ASSERT_EQ(settings_storage_get(&rawFs), 0);
    ASSERT_NE(rawFs, nullptr);
    auto *fs = static_cast<zms_fs *>(rawFs);
    std::array<uint8_t, 256> filler{};
    for (uint16_t i = 0; i < 256U && zms_active_sector_free_space(fs) >= 600; ++i)
    {
        filler[0] = static_cast<uint8_t>(i);
        ASSERT_EQ(storage.write(fillerKey, filler.data(), filler.size()), 0);
    }
    const auto freeBytes = zms_active_sector_free_space(fs);
    ASSERT_GE(freeBytes, 0);
    ASSERT_LT(freeBytes, 600);
    const uint64_t originalSector = fs->ate_wra >> 32;

    EventDispatcher dispatcher;
    StrictMock<MockPumpDevice> device;
    FakeClock clock{0};
    TestablePumpService service(dispatcher, device, storage, clock);
    allowAudioCalls(device);
    EXPECT_CALL(device, init()).Times(1);
    service.init();
    ASSERT_FALSE(service.hasInitFailure());

    // act: lowering limits commits THERAPY_CONFIG through ZMS garbage collection on the 4 KiB pump workqueue.
    auto limits = service.getDeliveryLedger().getSafetyLimits();
    limits.maxBasalRateUph = 1.0f;
    dispatcher.dispatch(SafetyLimitsUpdate{limits});
    service.flushCommands();

    // assert: the atomic THERAPY_CONFIG write advanced the active sector and persisted both limit and clamped rate.
    EXPECT_NE(fs->ate_wra >> 32, originalSector);
    EXPECT_FLOAT_EQ(service.getDeliveryLedger().getSafetyLimits().maxBasalRateUph, 1.0f);
    EXPECT_FLOAT_EQ(service.getDeliveryLedger().getBasalProfile().segments[0].rateUph, 1.0f);
    EXPECT_EQ(storage.remove(fillerKey), 0);
    EXPECT_EQ(storage.remove(StorageKey::THERAPY_CONFIG), 0);
}

TEST(PumpServiceStartupTest, ClockSetWritesThePendingBootClampGroupOnce)
{
    // arrange
    constexpr time_t now = 1700006400;
    InMemoryStorage storage;
    DeliveryLedger setup(storage);
    ASSERT_EQ(setup.init(), 0);
    BasalProfile profile{};
    profile.segmentCount = 2U;
    profile.segments[0] = {0U, 3.0f};
    profile.segments[1] = {720U, 4.0f};
    ASSERT_EQ(setup.saveBasalProfile(profile), 0);
    ASSERT_EQ(setup.flushBasalTemplateHistory(now), 0);
    const uint32_t firstSequence = setup.getNextLogSequence();
    auto limits = setup.getSafetyLimits();
    limits.maxBasalRateUph = 1.0f;
    ASSERT_EQ(setup.saveSafetyLimits(limits), 0);
    EventDispatcher dispatcher;
    StrictMock<MockPumpDevice> device;
    FakeClock clock{0};
    TestablePumpService service(dispatcher, device, storage, clock);
    allowAudioCalls(device);
    EXPECT_CALL(device, init()).Times(1);
    service.init();
    EXPECT_EQ(service.getDeliveryLedger().getNextLogSequence(), firstSequence);

    // act: the state worker flushes the group once when the clock first becomes valid.
    dispatcher.dispatch(SetClock{now + 60});
    service.flushCommands();
    dispatcher.dispatch(SetClock{now + 61});
    service.flushCommands();

    // assert
    auto &ledger = service.getDeliveryLedger();
    EXPECT_EQ(ledger.pendingBasalHistoryMask(), 0U);
    std::array<LedgerLogEntry, 8> entries{};
    size_t count = 0U;
    ASSERT_TRUE(ledger.readLogPageBySequence(firstSequence, entries.data(), entries.size(), count));
    uint8_t block = 0U;
    for (size_t i = 0U; i < count; ++i)
    {
        if (entries[i].type == LedgerEventType::BASAL_PROFILE_BLOCK_CHANGED)
        {
            EXPECT_EQ(entries[i].detail, history_detail::pack(++block, 1U));
            EXPECT_EQ(entries[i].timestamp, now + 60);
            EXPECT_FLOAT_EQ(entries[i].units, 1.0f);
        }
    }
    EXPECT_EQ(block, 2U);
}

TEST(PumpServiceStartupTest, PreClockLimitCutsCoalesceToEffectiveProfileHistory)
{
    // arrange: boot with no clock and a stored active profile above the limit.
    constexpr time_t now = 1700006400;
    InMemoryStorage storage;
    DeliveryLedger setup(storage);
    ASSERT_EQ(setup.init(), 0);
    BasalProfile profile{};
    profile.segmentCount = 1U;
    profile.segments[0] = {0U, 3.0f};
    ASSERT_EQ(setup.saveBasalProfile(profile), 0);
    ASSERT_EQ(setup.flushBasalTemplateHistory(now), 0);
    const uint32_t firstSequence = setup.getNextLogSequence();
    auto limits = setup.getSafetyLimits();
    limits.maxBasalRateUph = 1.0f;
    ASSERT_EQ(setup.saveSafetyLimits(limits), 0);

    EventDispatcher dispatcher;
    StrictMock<MockPumpDevice> device;
    FakeClock clock{0};
    TestablePumpService service(dispatcher, device, storage, clock);
    allowAudioCalls(device);
    EXPECT_CALL(device, init()).Times(1);
    service.init();
    ASSERT_FALSE(service.hasInitFailure());

    // act: apply two further limit cuts while the clock is still unset, then reboot and set the clock.
    limits.maxBasalRateUph = 0.5f;
    dispatcher.dispatch(SafetyLimitsUpdate{limits});
    service.flushCommands();
    limits.maxBasalRateUph = 0.25f;
    dispatcher.dispatch(SafetyLimitsUpdate{limits});
    service.flushCommands();

    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);
    ASSERT_EQ(rebooted.flushBasalTemplateHistory(now + 120), 0);

    // assert: one complete group is logged for the effective 0.25 U/h profile and never duplicated.
    std::array<LedgerLogEntry, 4> records{};
    size_t count = 0U;
    ASSERT_TRUE(rebooted.readLogPageBySequence(firstSequence, records.data(), records.size(), count));
    ASSERT_EQ(count, 1U);
    EXPECT_EQ(records[0].type, LedgerEventType::BASAL_PROFILE_BLOCK_CHANGED);
    EXPECT_FLOAT_EQ(records[0].units, 0.25f);
    const uint32_t nextSequence = rebooted.getNextLogSequence();
    DeliveryLedger finalBoot(storage);
    ASSERT_EQ(finalBoot.init(), 0);
    EXPECT_EQ(finalBoot.flushBasalTemplateHistory(now + 180), 0);
    EXPECT_EQ(finalBoot.getNextLogSequence(), nextSequence);
}

TEST(PumpServiceRecoveryTest, StorageFaultResetPreservesHealthyLimitsAndRequiresReprime)
{
    // Arrange
    InMemoryStorage storage;
    storeUtcTimeZone(storage);
    FakeClock clock{1700006400 + 8 * 3600};

    // Persist a tight 2.0 U maxSingleBolusUnits limit before corrupting only "hist"
    {
        DeliveryLedger setup(storage);
        ASSERT_EQ(setup.init(), 0);
        SafetyLimits tight{};
        tight.maxSingleBolusUnits = 2.0f;
        ASSERT_EQ(setup.saveSafetyLimits(tight), 0);
    }
    storage.corruptKey(StorageKey::HISTORY, {0xDE, 0xAD, 0xBE, 0xEF});

    EventDispatcher disp;
    StrictMock<MockPumpDevice> dev;
    TestablePumpService svc(disp, dev, storage, clock);
    allowAudioCalls(dev);

    EXPECT_CALL(dev, init()).Times(1);
    EXPECT_CALL(dev, checkMagneticField()).WillRepeatedly(::testing::Return(MagneticCheckResult::OK));
    svc.init();
    ASSERT_TRUE(svc.getSafetySupervisor().isFaulted());

    std::vector<SafetyRejectionEvent> rejections;
    disp.subscribe<SafetyRejectionEvent>([&](const SafetyRejectionEvent &r) { rejections.push_back(r); });

    // Act
    disp.dispatch(StorageFaultReset{});
    svc.flushCommands();

    // Assert
    EXPECT_FALSE(svc.getSafetySupervisor().isFaulted());
    EXPECT_FALSE(svc.getSafetySupervisor().isPrimed());
    EXPECT_FLOAT_EQ(svc.getSafetySupervisor().getLimits().maxSingleBolusUnits, 2.0f);

    // Arrange
    // Prime the pump after recovery
    PumpStatus st{};
    st.reservoirAttached = true;
    st.reservoirLevel = SFloat(100.0f);
    st.operationalState = OperationalState::STANDBY;
    st.calibrated = true;
    svc.emitStatus(st);
    EXPECT_CALL(dev, onPrimeRequest()).Times(1);
    disp.dispatch(PrimeRequest{});
    svc.flushCommands();
    st.operationalState = OperationalState::READY;
    st.primed = true;
    svc.emitStatus(st);

    // Act
    // Preserved 2.0 U limit still rejects 5.0 U bolus, while 1.0 U succeeds
    disp.dispatch(BolusRequest{5.0f, clock.now()});
    svc.flushCommands();

    // Assert
    ASSERT_EQ(rejections.size(), 1U);
    EXPECT_EQ(rejections[0].reason, SafetyRejectReason::EXCEEDS_MAX_SINGLE_BOLUS);

    // Act & Assert
    EXPECT_CALL(dev, onBolusRequest(1.0f, clock.now(), _)).Times(1);
    disp.dispatch(BolusRequest{1.0f, clock.now()});
    svc.flushCommands();
}

TEST(PumpServiceClockShiftTest, ClockJumpAckShiftsTimestampsAndSurvivesReboot)
{
    // Arrange
    InMemoryStorage storage;
    storeUtcTimeZone(storage);
    FakeClock clock{1700006400 + 8 * 3600};

    {
        EventDispatcher disp;
        StrictMock<MockPumpDevice> dev;
        TestablePumpService svc(disp, dev, storage, clock);
        std::vector<SafetyRejectionEvent> rejections;
        disp.subscribe<SafetyRejectionEvent>([&](const SafetyRejectionEvent &r) { rejections.push_back(r); });

        EXPECT_CALL(dev, init()).Times(1);
        allowAudioCalls(dev);
        svc.init();

        PumpStatus st{};
        st.reservoirAttached = true;
        st.reservoirLevel = SFloat(200.0f);
        st.operationalState = OperationalState::READY;
        st.primed = true;
        st.calibrated = true;
        svc.emitStatus(st);

        // Act
        // Case 1: 15 U given 10 min ago, clock set back 1 hour, acknowledge -> still counts for 50 min
        EXPECT_CALL(dev, onBolusRequest(15.0f, clock.now(), _)).Times(1);
        disp.dispatch(BolusRequest{15.0f, clock.now()});
        svc.flushCommands();
        svc.emitBolusProgress(BolusProgressUpdate{15.0f, clock.now(), 15.0f, clock.now() + 1, true});

        clock.advance(600); // 10 min later
        clock.jumpWallClock(-3600);
        disp.dispatch(BolusRequest{6.0f, clock.now()});
        svc.flushCommands();

        // Assert
        ASSERT_EQ(rejections.size(), 1U);
        EXPECT_EQ(rejections.back().reason, SafetyRejectReason::CLOCK_JUMP);

        // Act
        disp.dispatch(ClockJumpAcknowledge{});
        svc.flushCommands();

        // Still within 1 hour (10 min old) -> 15 + 6 > 20 U hourly cap
        disp.dispatch(BolusRequest{6.0f, clock.now()});
        svc.flushCommands();

        // Assert
        ASSERT_EQ(rejections.size(), 2U);
        EXPECT_EQ(rejections.back().reason, SafetyRejectReason::EXCEEDS_MAX_HOURLY_DELIVERY);

        // Act & Assert
        // 51 min later -> original 15 U is now 61 min old -> 6 U allowed
        clock.advance(3060);
        EXPECT_CALL(dev, onBolusRequest(6.0f, clock.now(), _)).Times(1);
        disp.dispatch(BolusRequest{6.0f, clock.now()});
        svc.flushCommands();
        svc.emitBolusProgress(BolusProgressUpdate{6.0f, clock.now(), 6.0f, clock.now() + 1, true});

        // Act
        // Case 2: 4 hours later, clock set back 1 day, acknowledge -> old 6 U does NOT block
        clock.advance(4 * 3600);
        clock.jumpWallClock(-86400);
        disp.dispatch(BolusRequest{15.0f, clock.now()});
        svc.flushCommands();

        // Assert
        EXPECT_EQ(rejections.back().reason, SafetyRejectReason::CLOCK_JUMP);

        // Act & Assert
        disp.dispatch(ClockJumpAcknowledge{});
        svc.flushCommands();
        EXPECT_CALL(dev, onBolusRequest(15.0f, clock.now(), _)).Times(1);
        disp.dispatch(BolusRequest{15.0f, clock.now()});
        svc.flushCommands();
        svc.emitBolusProgress(BolusProgressUpdate{15.0f, clock.now(), 15.0f, clock.now() + 1, true});

        // Act
        // Case 3: 10 min later, clock jumps FORWARD +2 hours, acknowledge -> 15 U STILL counts (cannot bypass cap)
        clock.advance(600);
        clock.jumpWallClock(7200);
        disp.dispatch(BolusRequest{6.0f, clock.now()});
        svc.flushCommands();

        // Assert
        EXPECT_EQ(rejections.back().reason, SafetyRejectReason::CLOCK_JUMP);

        // Act
        disp.dispatch(ClockJumpAcknowledge{});
        svc.flushCommands();
        disp.dispatch(BolusRequest{6.0f, clock.now()});
        svc.flushCommands();

        // Assert
        EXPECT_EQ(rejections.back().reason, SafetyRejectReason::EXCEEDS_MAX_HOURLY_DELIVERY);
    }

    // Arrange
    // Case 4: Reboot after backward clock correction + acknowledge -> does NOT re-block with CLOCK_JUMP
    clock.advance(3600);
    EventDispatcher disp2;
    StrictMock<MockPumpDevice> dev2;
    TestablePumpService svc2(disp2, dev2, storage, clock);
    EXPECT_CALL(dev2, init()).Times(1);
    svc2.init();
    svc2.getSafetySupervisor().setCalibrated(true);

    // Act & Assert
    EXPECT_CALL(dev2, onBolusRequest(1.0f, clock.now(), _)).Times(1);
    disp2.dispatch(BolusRequest{1.0f, clock.now()});
    svc2.flushCommands();
}

namespace
{
    K_THREAD_STACK_DEFINE(sQueueFullTestWqStack, 4096U);

    struct BlockerWork
    {
        struct k_work work;
        struct k_sem *started;
        struct k_sem *release;
    };
} // namespace

TEST(PumpServiceQueueFullTest, FullCommandQueueEmitsRejectionAndNeverDropsUsbInterlock)
{
    // Arrange
    struct k_work_q wq = {};
    k_work_queue_init(&wq);
    k_work_queue_start(&wq, sQueueFullTestWqStack, K_THREAD_STACK_SIZEOF(sQueueFullTestWqStack), 5, nullptr);

    EventDispatcher disp;
    StrictMock<MockPumpDevice> dev;
    InMemoryStorage storage;
    storeUtcTimeZone(storage);
    FakeClock clock{1700006400 + 8 * 3600};
    TestablePumpService svc(disp, dev, storage, clock, wq);

    std::vector<SafetyRejectionEvent> rejections;
    disp.subscribe<SafetyRejectionEvent>([&](const SafetyRejectionEvent &r) { rejections.push_back(r); });

    EXPECT_CALL(dev, init()).Times(1);
    allowAudioCalls(dev);
    svc.init();

    PumpStatus st{};
    st.reservoirAttached = true;
    st.reservoirLevel = SFloat(100.0f);
    st.operationalState = OperationalState::READY;
    st.primed = true;
    svc.emitStatus(st);

    // Block the service workqueue so the 8-entry k_msgq fills up completely
    struct k_sem started = {};
    struct k_sem release = {};
    k_sem_init(&started, 0, 1);
    k_sem_init(&release, 0, 1);
    BlockerWork blocker{};
    blocker.started = &started;
    blocker.release = &release;
    k_work_init(&blocker.work, [](struct k_work *w) {
        auto *b = CONTAINER_OF(w, BlockerWork, work);
        k_sem_give(b->started);
        (void)k_sem_take(b->release, K_FOREVER);
    });
    ASSERT_GE(k_work_submit_to_queue(&wq, &blocker.work), 0);
    ASSERT_EQ(k_sem_take(&started, K_MSEC(500)), 0);

    // Act
    // Fill all 8 slots, then send a 9th BolusRequest (must immediately reject with PUMP_BUSY)
    for (size_t i = 0U; i < TestablePumpService::COMMAND_QUEUE_DEPTH; ++i)
    {
        disp.dispatch(ClockJumpAcknowledge{});
    }
    disp.dispatch(BolusRequest{1.0f, clock.now()});

    // Assert
    ASSERT_EQ(rejections.size(), 1U);
    EXPECT_EQ(rejections[0].reason, SafetyRejectReason::PUMP_BUSY);

    // A phone that reads the history uses its own 1-slot queue (not starved by a full clinical queue),
    // and a second concurrent history request replies empty with no alarm on the pump.
    std::vector<HistoryPage> pages;
    disp.subscribe<HistoryPage>([&](const HistoryPage &page) { pages.push_back(page); });
    disp.dispatch(RequestHistoryPage{7U});
    EXPECT_TRUE(pages.empty());
    disp.dispatch(RequestHistoryPage{8U});
    ASSERT_EQ(pages.size(), 1U);
    EXPECT_FALSE(pages[0].valid);
    EXPECT_EQ(pages[0].firstSequence, 8U);
    EXPECT_EQ(rejections.size(), 1U);

    // Act
    // While queue is still 100% full, plug in USB-C: interlock MUST NOT be dropped
    disp.dispatch(UsbConnectionStateChanged{true});

    // Unblock workqueue and drain
    k_sem_give(&release);
    svc.flushCommands();

    // Subsequent bolus MUST be rejected with USB_WEAR_INTERLOCK
    disp.dispatch(BolusRequest{1.0f, clock.now()});
    svc.flushCommands();

    // Assert
    ASSERT_GE(rejections.size(), 2U);
    EXPECT_EQ(rejections.back().reason, SafetyRejectReason::USB_WEAR_INTERLOCK);
}

TEST(PumpServiceVirtualDeviceTest, VirtualPumpDevicePrimesAndDeliversBolus)
{
    // Arrange
    class VirtualBridge : public IPumpDeviceCallback
    {
    public:
        void setTarget(TestablePumpService *target)
        {
            mTarget = target;
        }
        void pumpStatusUpdate(const PumpStatus &status) override
        {
            if (mTarget != nullptr)
            {
                mTarget->emitStatus(status);
            }
        }
        void bolusProgressUpdate(const BolusProgressUpdate &update) override
        {
            if (mTarget != nullptr)
            {
                mTarget->emitBolusProgress(update);
            }
        }

    private:
        TestablePumpService *mTarget{nullptr};
    };

    EventDispatcher disp;
    InMemoryStorage storage;
    storeUtcTimeZone(storage);
    FakeClock clock{1700006400 + 8 * 3600};
    VirtualBridge bridge;
    VirtualPumpDevice::TimingConfig fastTiming{};
    fastTiming.primeStepMs = 5U;
    fastTiming.primeSteps = 4U;
    fastTiming.retractTickMs = 5U;
    fastTiming.retractMinMs = 15U;
    fastTiming.retractMaxMs = 40U;
    fastTiming.calibrateTickMs = 5U;
    fastTiming.calibrateStepPct = 25U;
    VirtualPumpDevice virtualDevice(bridge, fastTiming);
    TestablePumpService svc(disp, virtualDevice, storage, clock);
    bridge.setTarget(&svc);

    std::vector<SafetyRejectionEvent> rejections;
    disp.subscribe<SafetyRejectionEvent>([&](const SafetyRejectionEvent &r) { rejections.push_back(r); });

    // Act
    svc.init();
    k_sleep(K_MSEC(50));
    svc.flushCommands();

    // Assert
    EXPECT_TRUE(svc.getSafetySupervisor().isReservoirAttached());
    EXPECT_FALSE(svc.getSafetySupervisor().isPrimed());

    // Act
    disp.dispatch(PrimeRequest{});
    svc.flushCommands();
    k_sleep(K_MSEC(120));
    svc.flushCommands();

    // Assert
    EXPECT_TRUE(svc.getSafetySupervisor().isPrimed());
    EXPECT_EQ(svc.getSafetySupervisor().getActiveMode(), PumpActiveMode::IDLE);

    // Act
    disp.dispatch(BolusRequest{0.1f, clock.now()});
    svc.flushCommands();
    k_sleep(K_MSEC(50));
    svc.flushCommands();

    // Assert
    EXPECT_TRUE(rejections.empty());
    EXPECT_NEAR(svc.getDeliveryLedger().getTotalConfirmedUnits(), 0.1f, 1e-3f);

    // Act
    disp.dispatch(RetractRequest{});
    svc.flushCommands();
    k_sleep(K_MSEC(120));
    svc.flushCommands();

    // Assert
    EXPECT_FALSE(svc.getSafetySupervisor().isPrimed());
    EXPECT_EQ(svc.getSafetySupervisor().getActiveMode(), PumpActiveMode::IDLE);
}

TEST(PumpServiceQueueFullTest, NonCriticalTrafficFlood_Should_NotStarveClinicalCommands)
{
    // Arrange
    struct BlockerWork
    {
        struct k_work work;
        struct k_sem *started;
        struct k_sem *release;
    };

    static K_THREAD_STACK_DEFINE(sFloodWorkqStack, 4096);
    static struct k_work_q sFloodWorkq = {};
    static bool sFloodWorkqStarted = false;
    if (!sFloodWorkqStarted)
    {
        k_work_queue_init(&sFloodWorkq);
        k_work_queue_start(&sFloodWorkq, sFloodWorkqStack, K_THREAD_STACK_SIZEOF(sFloodWorkqStack), 5, nullptr);
        sFloodWorkqStarted = true;
    }

    EventDispatcher disp;
    StrictMock<MockPumpDevice> device;
    allowAudioCalls(device);
    InMemoryStorage storage;
    storeUtcTimeZone(storage);
    FakeClock clock{1700006400 + 8 * 3600};
    TestablePumpService svc(disp, device, storage, clock, sFloodWorkq);
    EXPECT_CALL(device, init()).Times(1);
    svc.init();

    PumpStatus ready{};
    ready.operationalState = OperationalState::READY;
    ready.reservoirAttached = true;
    ready.reservoirLevel = SFloat(150.0f);
    ready.primed = true;
    ready.calibrated = true;
    svc.emitStatus(ready);

    std::vector<SafetyRejectionEvent> rejections;
    disp.subscribe<SafetyRejectionEvent>([&](const SafetyRejectionEvent &r) { rejections.push_back(r); });

    struct k_sem started = {};
    struct k_sem release = {};
    k_sem_init(&started, 0, 1);
    k_sem_init(&release, 0, 1);
    BlockerWork blocker{};
    blocker.started = &started;
    blocker.release = &release;
    k_work_init(&blocker.work, [](struct k_work *w) {
        auto *b = CONTAINER_OF(w, BlockerWork, work);
        k_sem_give(b->started);
        (void)k_sem_take(b->release, K_FOREVER);
    });
    ASSERT_GE(k_work_submit_to_queue(&sFloodWorkq, &blocker.work), 0);
    ASSERT_EQ(k_sem_take(&started, K_MSEC(500)), 0);

    // Act: flood non-critical HMI chimes, snapshot requests, and history requests while worker is blocked
    for (int i = 0; i < 50; ++i)
    {
        disp.dispatch(HmiAudioRequest{AudioTone::HMI_KEY_CLICK});
    }
    for (int i = 0; i < 20; ++i)
    {
        disp.dispatch(RequestPumpState{});
    }
    for (int i = 0; i < 10; ++i)
    {
        disp.dispatch(RequestHistoryPage{static_cast<uint32_t>(i + 1)});
    }

    // Clinical bolus must still fit cleanly in mCommandQueue with zero PUMP_BUSY rejections
    EXPECT_CALL(device, onBolusRequest(1.0f, clock.now(), _)).Times(1);
    disp.dispatch(BolusRequest{1.0f, clock.now()});

    k_sem_give(&release);
    svc.flushCommands();

    // Assert
    EXPECT_TRUE(rejections.empty());
}

TEST(PumpServiceQueueFullTest, FullCommandQueue_Should_ReturnBusyAnswerForPhoneAlarmCommands)
{
    // Arrange
    struct BlockerWork
    {
        struct k_work work;
        struct k_sem *started;
        struct k_sem *release;
    };

    static K_THREAD_STACK_DEFINE(sAlarmBusyWorkqStack, 4096);
    static struct k_work_q sAlarmBusyWorkq = {};
    static bool sAlarmBusyWorkqStarted = false;
    if (!sAlarmBusyWorkqStarted)
    {
        k_work_queue_init(&sAlarmBusyWorkq);
        k_work_queue_start(&sAlarmBusyWorkq, sAlarmBusyWorkqStack, K_THREAD_STACK_SIZEOF(sAlarmBusyWorkqStack), 5,
                           nullptr);
        sAlarmBusyWorkqStarted = true;
    }

    EventDispatcher disp;
    StrictMock<MockPumpDevice> device;
    allowAudioCalls(device);
    InMemoryStorage storage;
    storeUtcTimeZone(storage);
    FakeClock clock{1700006400 + 8 * 3600};
    TestablePumpService svc(disp, device, storage, clock, sAlarmBusyWorkq);
    EXPECT_CALL(device, init()).Times(1);
    svc.init();

    // Raise an active alarm so ingress sequence lookup succeeds
    disp.dispatch(PumpAnnunciationStatus{AnnunciationType::BATTERY_LOW, false});
    svc.flushCommands();

    std::vector<RequestAnswer> answers;
    disp.subscribe<RequestAnswer>([&](const RequestAnswer &a) { answers.push_back(a); });

    struct k_sem started = {};
    struct k_sem release = {};
    k_sem_init(&started, 0, 1);
    k_sem_init(&release, 0, 1);
    BlockerWork blocker{};
    blocker.started = &started;
    blocker.release = &release;
    k_work_init(&blocker.work, [](struct k_work *w) {
        auto *b = CONTAINER_OF(w, BlockerWork, work);
        k_sem_give(b->started);
        (void)k_sem_take(b->release, K_FOREVER);
    });
    ASSERT_GE(k_work_submit_to_queue(&sAlarmBusyWorkq, &blocker.work), 0);
    ASSERT_EQ(k_sem_take(&started, K_MSEC(500)), 0);

    // Fill all 8 clinical command slots
    for (size_t i = 0U; i < TestablePumpService::COMMAND_QUEUE_DEPTH; ++i)
    {
        disp.dispatch(ClockJumpAcknowledge{});
    }

    // Act: dispatch phone AlarmAcknowledge and AlarmSnooze while queue is full
    disp.dispatch(AlarmAcknowledge{AnnunciationType::BATTERY_LOW, RequestId{RequestSource::PHONE, 41U}});
    disp.dispatch(AlarmSnooze{AnnunciationType::BATTERY_LOW, RequestId{RequestSource::PHONE, 42U}});

    // Assert: immediate PUMP_BUSY RequestAnswer for both
    ASSERT_EQ(answers.size(), 2U);
    EXPECT_EQ(answers[0].request.number, 41U);
    EXPECT_EQ(answers[0].kind, RequestKind::ALARM_ACK);
    EXPECT_FALSE(answers[0].accepted);
    EXPECT_EQ(answers[0].reason, SafetyRejectReason::PUMP_BUSY);

    EXPECT_EQ(answers[1].request.number, 42U);
    EXPECT_EQ(answers[1].kind, RequestKind::ALARM_SNOOZE);
    EXPECT_FALSE(answers[1].accepted);
    EXPECT_EQ(answers[1].reason, SafetyRejectReason::PUMP_BUSY);

    k_sem_give(&release);
    svc.flushCommands();
}

TEST(PumpServiceQueueFullTest, StorageStall_Should_NotBlockStopOrNonCriticalIngress)
{
    // Arrange
    static K_THREAD_STACK_DEFINE(sStallWorkqStack, 4096);
    static struct k_work_q sStallWorkq = {};
    static bool sStallWorkqStarted = false;
    if (!sStallWorkqStarted)
    {
        k_work_queue_init(&sStallWorkq);
        k_work_queue_start(&sStallWorkq, sStallWorkqStack, K_THREAD_STACK_SIZEOF(sStallWorkqStack), 5, nullptr);
        sStallWorkqStarted = true;
    }

    EventDispatcher disp;
    StrictMock<MockPumpDevice> device;
    allowAudioCalls(device);
    InMemoryStorage storage;
    storeUtcTimeZone(storage);
    FakeClock clock{1700006400 + 8 * 3600};
    TestablePumpService svc(disp, device, storage, clock, sStallWorkq);
    EXPECT_CALL(device, init()).Times(1);
    svc.init();

    PumpStatus ready{};
    ready.operationalState = OperationalState::READY;
    ready.reservoirAttached = true;
    ready.reservoirLevel = SFloat(150.0f);
    ready.primed = true;
    ready.calibrated = true;
    svc.emitStatus(ready);
    disp.dispatch(PumpAnnunciationStatus{AnnunciationType::BATTERY_LOW, false});

    struct k_sem inWrite = {};
    struct k_sem releaseWrite = {};
    k_sem_init(&inWrite, 0, 1);
    k_sem_init(&releaseWrite, 0, 1);
    bool stallArmed = true;
    storage.setOnWrite([&](uint32_t) {
        if (stallArmed)
        {
            stallArmed = false;
            k_sem_give(&inWrite);
            (void)k_sem_take(&releaseWrite, K_FOREVER);
        }
    });

    // Trigger a command that acquires mMutex and performs a flash write, stalling sStallWorkq inside write()
    SafetyLimits updatedLimits = svc.getSafetySupervisor().getLimits();
    updatedLimits.maxSingleBolusUnits = 10.0f;
    disp.dispatch(SafetyLimitsUpdate{updatedLimits});
    ASSERT_EQ(k_sem_take(&inWrite, K_MSEC(500)), 0);

    // Act: while mMutex is held inside a stalled NVS write, stops and non-critical/alarm ingress must NOT block
    disp.dispatch(HmiAudioRequest{AudioTone::HMI_KEY_CLICK});
    disp.dispatch(RequestPumpState{});
    disp.dispatch(RequestHistoryPage{0U});
    disp.dispatch(AlarmAcknowledge{AnnunciationType::BATTERY_LOW});
    EXPECT_CALL(device, onStopBolusRequest()).Times(1);
    disp.dispatch(StopBolus{});

    // Unblock storage and drain cleanly
    k_sem_give(&releaseWrite);
    svc.flushCommands();

    // Assert: queued update applied after storage resumed
    EXPECT_FLOAT_EQ(svc.getSafetySupervisor().getLimits().maxSingleBolusUnits, 10.0f);
}

TEST_F(PumpServiceTest, MidBolusBackwardClockJumpDoesNotFreeHourlyCap)
{
    // Arrange
    makePumpReady(150.0f);
    SafetyLimits limits = mService.getSafetySupervisor().getLimits();
    limits.maxSingleBolusUnits = 15.0f;
    limits.maxHourlyDeliveryUnits = 20.0f;
    dispatchAndFlush(SafetyLimitsUpdate{limits});

    // Start a 15 U bolus
    const time_t startTs = mClock.now();
    EXPECT_CALL(mMockDevice, onBolusRequest(15.0f, startTs, _)).Times(1);
    dispatchAndFlush(BolusRequest{15.0f, startTs});

    // Act
    // Clock jumps back 1 day WHILE bolus is running, then bolus completes
    mClock.advance(30);
    mClock.jumpWallClock(-86400);
    mService.emitBolusProgress(BolusProgressUpdate{15.0f, startTs, 15.0f, mClock.now(), true});

    // Next bolus is blocked by latched clock jump
    mClock.advance(10);
    dispatchAndFlush(BolusRequest{10.0f, mClock.now()});

    // Assert
    ASSERT_FALSE(mRejections.empty());
    EXPECT_EQ(mRejections.back().reason, SafetyRejectReason::CLOCK_JUMP);

    // Act
    // User acknowledges clock jump: must NOT double-shift the just-completed 15 U bolus out of the hourly window
    dispatchAndFlush(ClockJumpAcknowledge{});
    dispatchAndFlush(BolusRequest{10.0f, mClock.now()});

    // Assert
    EXPECT_EQ(mRejections.back().reason, SafetyRejectReason::EXCEEDS_MAX_HOURLY_DELIVERY);
}

TEST_F(PumpServiceTest, ForwardClockJumpThenRebootDoesNotFreeHourlyCap)
{
    // Arrange
    makePumpReady(150.0f);
    SafetyLimits limits = mService.getSafetySupervisor().getLimits();
    limits.maxSingleBolusUnits = 15.0f;
    limits.maxHourlyDeliveryUnits = 20.0f;
    dispatchAndFlush(SafetyLimitsUpdate{limits});

    const time_t startTs = mClock.now();
    EXPECT_CALL(mMockDevice, onBolusRequest(15.0f, startTs, _)).Times(1);
    dispatchAndFlush(BolusRequest{15.0f, startTs});
    mService.emitBolusProgress(BolusProgressUpdate{15.0f, startTs, 15.0f, mClock.now(), true});

    // Act
    // Clock jumps +2 hours forward: delivery is blocked AND shifted history is persisted immediately
    mClock.advance(10);
    mClock.jumpWallClock(7200);
    dispatchAndFlush(BolusRequest{10.0f, mClock.now()});

    // Assert
    ASSERT_FALSE(mRejections.empty());
    EXPECT_EQ(mRejections.back().reason, SafetyRejectReason::CLOCK_JUMP);

    // Arrange
    // Simulate reboot WITHOUT acknowledging the clock jump
    EventDispatcher rebootDisp;
    StrictMock<MockPumpDevice> rebootDev;
    FakeClock rebootClock{mClock.now() + 10};
    TestablePumpService rebootSvc(rebootDisp, rebootDev, mStorage, rebootClock);
    std::vector<SafetyRejectionEvent> rebootRej;
    rebootDisp.subscribe<SafetyRejectionEvent>([&](const SafetyRejectionEvent &r) { rebootRej.push_back(r); });
    EXPECT_CALL(rebootDev, init()).Times(1);
    allowAudioCalls(rebootDev);
    rebootSvc.init();

    PumpStatus ready{};
    ready.reservoirAttached = true;
    ready.reservoirLevel = SFloat(135.0f);
    ready.operationalState = OperationalState::READY;
    ready.primed = true;
    ready.calibrated = true;
    rebootSvc.emitStatus(ready);

    // Act
    // Another 10 U MUST still be rejected by the hourly cap (15 + 10 > 20)
    rebootDisp.dispatch(BolusRequest{10.0f, rebootClock.now()});
    rebootSvc.flushCommands();

    // Assert
    ASSERT_FALSE(rebootRej.empty());
    EXPECT_EQ(rebootRej.back().reason, SafetyRejectReason::EXCEEDS_MAX_HOURLY_DELIVERY);
}

TEST_F(PumpServiceTest, RepeatedSmallForwardClockNudgesDoNotFreeHourlyCap)
{
    // Arrange
    makePumpReady(150.0f);
    SafetyLimits limits = mService.getSafetySupervisor().getLimits();
    limits.maxSingleBolusUnits = 15.0f;
    limits.maxHourlyDeliveryUnits = 20.0f;
    dispatchAndFlush(SafetyLimitsUpdate{limits});

    const time_t startTs = mClock.now();
    EXPECT_CALL(mMockDevice, onBolusRequest(15.0f, startTs, _)).Times(1);
    dispatchAndFlush(BolusRequest{15.0f, startTs});
    mService.emitBolusProgress(BolusProgressUpdate{15.0f, startTs, 15.0f, mClock.now(), true});

    // Act
    // 7 forward nudges of +590 s each (below maxClockJumpSec=600, totaling >1 hour)
    for (int i = 0; i < 7; ++i)
    {
        mClock.advance(1);
        mClock.jumpWallClock(590);
        mService.tickBasal();
    }

    // 15 U bolus must still count inside the 1-hour window -> 10 U rejected
    dispatchAndFlush(BolusRequest{10.0f, mClock.now()});

    // Assert
    ASSERT_FALSE(mRejections.empty());
    EXPECT_EQ(mRejections.back().reason, SafetyRejectReason::EXCEEDS_MAX_HOURLY_DELIVERY);
}

TEST_F(PumpServiceTest, SafetyAlarmsAreLoggedToLedger)
{
    // Arrange
    constexpr uint16_t FIRST_ID = 0x1234U;
    mDispatcher.dispatch(AnnunciationIdBaseUpdated{FIRST_ID});
    makePumpReady(150.0f);
    const size_t beforeCount = mService.getDeliveryLedger().getLogCount();

    // Act
    // Exceed max single bolus -> ALARM logged with actual assigned IDS instance ID
    dispatchAndFlush(BolusRequest{25.0f, mClock.now()});

    // Assert
    ASSERT_FALSE(mRejections.empty());
    EXPECT_EQ(mRejections.back().reason, SafetyRejectReason::EXCEEDS_MAX_SINGLE_BOLUS);

    const size_t afterCount = mService.getDeliveryLedger().getLogCount();
    ASSERT_GT(afterCount, beforeCount);
    LedgerLogEntry entry{};
    ASSERT_TRUE(mService.getDeliveryLedger().getLogEntry(afterCount - 1U, entry));
    EXPECT_EQ(entry.type, LedgerEventType::ALARM);
    EXPECT_EQ(entry.code, static_cast<uint16_t>(AnnunciationType::MAX_DELIVERY));
    EXPECT_EQ(history_detail::high(entry.detail), AnnunciationEventState::PENDING);
    EXPECT_EQ(history_detail::low(entry.detail), FIRST_ID);
}

TEST_F(PumpServiceTest, SmallForwardTimeCorrectionDoesNotOverDeliverBasal)
{
    // Arrange
    makePumpReady(150.0f);
    BasalProfile profile{};
    profile.segmentCount = 1U;
    profile.segments[0] = BasalSegment{0U, 3.0f};
    dispatchAndFlush(BasalProfileUpdate{profile});
    mService.tickBasal(); // anchor at current wall time

    // Act
    // Advance monotonic uptime by 60 s, but wall clock by +360 s (+5 min CTS shift, below 600 s latch threshold)
    mClock.advance(60);
    mClock.jumpWallClock(300);
    // StrictMock mMockDevice has no expected onBolusRequest call -> must NOT deliver 0.30 U catch-up basal
    mService.tickBasal();

    // Assert
    // No clock jump latched, basal re-anchored cleanly, and next real 60 s delivers exactly 0.05 U
    EXPECT_FALSE(mService.getSafetySupervisor().isClockJumpLatched());
    mClock.advance(60);
    EXPECT_CALL(mMockDevice, onBolusRequest(::testing::FloatNear(0.05f, 1e-4f), mClock.now(), _)).Times(1);
    mService.tickBasal();
}

TEST_F(PumpServiceTest, SubToleranceForwardTimeCorrectionBoundsBasalByUptime)
{
    // Arrange
    // 4 U/h basal profile anchored at current time (60 s = 0.0667 U -> 0.05 U step; 90 s = 0.10 U)
    makePumpReady(150.0f);
    BasalProfile profile{};
    profile.segmentCount = 1U;
    profile.segments[0] = BasalSegment{0U, 4.0f};
    dispatchAndFlush(BasalProfileUpdate{profile});
    mService.tickBasal();

    // Act
    // Advance uptime by 60 s and wall clock by +30 s (90 s wall delta, within 60 s drift tolerance)
    mClock.advance(60);
    mClock.jumpWallClock(30);
    EXPECT_CALL(mMockDevice, onBolusRequest(::testing::FloatNear(0.05f, 1e-4f), mClock.now(), _)).Times(1);
    mService.tickBasal();

    // Assert
    // Bounded to 60 s monotonic elapsed time (0.05 U delivered, not 0.10 U) and no clock jump latched
    EXPECT_FALSE(mService.getSafetySupervisor().isClockJumpLatched());
}

TEST_F(PumpServiceTest, clockAlarm_Should_EndOnScreenPhoneAndBuzzer_When_ClockIsSet)
{
    // Arrange: the clock was never set and a bolus is refused
    EventDispatcher dispatcher;
    StrictMock<MockPumpDevice> device;
    InMemoryStorage storage;
    storeUtcTimeZone(storage);
    FakeClock clock{10, 10};
    TestablePumpService service(dispatcher, device, storage, clock);
    std::vector<PumpAnnunciationStatus> clockAlarms;
    std::vector<PumpTherapySnapshot> snapshots;
    dispatcher.subscribe<PumpAnnunciationStatus>([&](const PumpAnnunciationStatus &status) {
        if (status.annunciation == AnnunciationType::DATE_TIME_ISSUE)
        {
            clockAlarms.push_back(status);
        }
    });
    dispatcher.subscribe<PumpTherapySnapshot>([&](const PumpTherapySnapshot &snap) { snapshots.push_back(snap); });
    EXPECT_CALL(device, init()).Times(1);
    allowAudioCalls(device);
    service.init();
    PumpStatus ready{};
    ready.reservoirAttached = true;
    ready.reservoirLevel = SFloat(150.0f);
    ready.operationalState = OperationalState::READY;
    ready.primed = true;
    ready.calibrated = true;
    service.emitStatus(ready);
    dispatcher.dispatch(BolusRequest{1.0f, clock.now()});
    service.flushCommands();
    ASSERT_FALSE(clockAlarms.empty());
    EXPECT_FALSE(clockAlarms.back().cancel);
    EXPECT_FALSE(snapshots.back().deliveryReady);

    // Act
    clock.set(1700006400 + 8 * 3600);
    dispatcher.dispatch(RequestPumpState{});
    service.flushCommands();

    // Assert
    EXPECT_TRUE(clockAlarms.back().cancel);
    EXPECT_TRUE(snapshots.back().deliveryReady);
    const size_t count = clockAlarms.size();
    dispatcher.dispatch(RequestPumpState{});
    service.flushCommands();
    EXPECT_EQ(clockAlarms.size(), count);
}

TEST_F(PumpServiceTest, FirstCtsTimeSyncAfterIdleEpochTickDoesNotLockOutTherapy)
{
    // Arrange
    // Fresh pump with empty history starts on unsynced 1970 RTC
    EventDispatcher dispatcher;
    StrictMock<MockPumpDevice> device;
    InMemoryStorage storage;
    storeUtcTimeZone(storage);
    FakeClock clock{10, 10};
    TestablePumpService service(dispatcher, device, storage, clock);
    std::vector<SafetyRejectionEvent> rejections;
    dispatcher.subscribe<SafetyRejectionEvent>([&](const SafetyRejectionEvent &ev) { rejections.push_back(ev); });
    EXPECT_CALL(device, init()).Times(1);
    allowAudioCalls(device);
    service.init();

    PumpStatus ready{};
    ready.reservoirAttached = true;
    ready.reservoirLevel = SFloat(150.0f);
    ready.operationalState = OperationalState::READY;
    ready.primed = true;
    ready.calibrated = true;
    service.emitStatus(ready);

    // Act
    // Idle basal tick runs at unsynced epoch time, then therapy attempt before CTS sync is rejected without latch
    clock.advance(60);
    service.tickBasal();
    dispatcher.dispatch(BolusRequest{1.0f, clock.now()});
    service.flushCommands();

    // Assert
    ASSERT_FALSE(rejections.empty());
    EXPECT_EQ(rejections.back().reason, SafetyRejectReason::CLOCK_JUMP);
    EXPECT_FALSE(service.getSafetySupervisor().isClockJumpLatched());

    // Act
    // BLE CTS syncs real wall clock for the first time
    clock.set(1700006400 + 8 * 3600);
    EXPECT_CALL(device, onBolusRequest(1.0f, clock.now(), _)).Times(1);
    dispatcher.dispatch(BolusRequest{1.0f, clock.now()});
    service.flushCommands();

    // Assert
    // Therapy succeeds immediately with no false CLOCK_JUMP lockout
    EXPECT_FALSE(service.getSafetySupervisor().isClockJumpLatched());
}

TEST_F(PumpServiceTest, RequestPumpStatePublishesTherapySnapshot)
{
    // Arrange
    makePumpReady(185.0f);
    BasalProfile profile{};
    profile.segmentCount = 1U;
    profile.segments[0] = BasalSegment{0U, 0.85f};
    dispatchAndFlush(BasalProfileUpdate{profile});

    std::vector<PumpTherapySnapshot> snapshots;
    EXPECT_TRUE(mDispatcher.subscribe<PumpTherapySnapshot>(
        [&](const PumpTherapySnapshot &snap) { snapshots.push_back(snap); }));

    // Act
    dispatchAndFlush(RequestPumpState{});

    // Assert
    ASSERT_EQ(snapshots.size(), 1U);
    EXPECT_TRUE(snapshots[0].reservoirAttached);
    EXPECT_TRUE(snapshots[0].primed);
    EXPECT_FLOAT_EQ(snapshots[0].reservoirLevelUnits, 185.0f);
    EXPECT_FLOAT_EQ(snapshots[0].scheduledBasalRateUph, 0.85f);
    EXPECT_FLOAT_EQ(snapshots[0].effectiveBasalRateUph, 0.85f);
}

TEST_F(PumpServiceTest, ClockJumpRejectedBolusPublishesUpdatedLockoutAndCanceledTbrSnapshot)
{
    // Arrange
    makePumpReady(185.0f);
    dispatchAndFlush(TempBasalRequest{1.50f, 60U, mClock.now()});
    ASSERT_TRUE(mService.getBasalScheduler().isTbrActive());

    std::vector<PumpTherapySnapshot> snapshots;
    EXPECT_TRUE(mDispatcher.subscribe<PumpTherapySnapshot>(
        [&](const PumpTherapySnapshot &snap) { snapshots.push_back(snap); }));

    // Act — clock jumps forward +2h, first operation is a bolus which gets rejected
    mClock.advance(10);
    mClock.jumpWallClock(7200);
    dispatchAndFlush(BolusRequest{2.0f, mClock.now()});

    // Assert — snapshot was published immediately with clockJumpLatched and canceled TBR
    ASSERT_FALSE(snapshots.empty());
    EXPECT_TRUE(snapshots.back().clockJumpLatched);
    EXPECT_FALSE(snapshots.back().activeTbr.active);
    ASSERT_FALSE(mRejections.empty());
    EXPECT_EQ(mRejections.back().reason, SafetyRejectReason::CLOCK_JUMP);
}

TEST_F(PumpServiceTest, BolusProgressCarriesDeliveryKindForBolusAndBasal)
{
    // Arrange
    makePumpReady(185.0f);
    BasalProfile profile{};
    profile.segmentCount = 1U;
    profile.segments[0] = BasalSegment{0U, 3.0f};
    dispatchAndFlush(BasalProfileUpdate{profile});

    std::vector<BolusProgressUpdate> progressEvents;
    EXPECT_TRUE(mDispatcher.subscribe<BolusProgressUpdate>(
        [&](const BolusProgressUpdate &ev) { progressEvents.push_back(ev); }));

    // Act — user bolus completes
    const time_t bolusTs = mClock.now();
    EXPECT_CALL(mMockDevice, onBolusRequest(3.0f, bolusTs, _)).Times(1);
    dispatchAndFlush(BolusRequest{3.0f, bolusTs});
    mService.emitBolusProgress(BolusProgressUpdate{3.0f, bolusTs, 3.0f, bolusTs + 10, true});

    // Act — scheduled basal micro-bolus triggers and completes
    mService.tickBasal(); // anchor
    mClock.advance(60);   // 3.0 U/h * 1 min = 0.05 U
    EXPECT_CALL(mMockDevice, onBolusRequest(::testing::FloatNear(0.05f, 1e-4f), mClock.now(), _)).Times(1);
    mService.tickBasal();
    mService.emitBolusProgress(BolusProgressUpdate{0.05f, mClock.now(), 0.05f, mClock.now() + 1, true});

    // Assert — user bolus tagged BOLUS, basal micro-bolus tagged BASAL
    ASSERT_EQ(progressEvents.size(), 2U);
    EXPECT_EQ(progressEvents[0].kind, DeliveryKind::BOLUS);
    EXPECT_FLOAT_EQ(progressEvents[0].deliveredAmount, 3.0f);
    EXPECT_EQ(progressEvents[1].kind, DeliveryKind::BASAL);
    EXPECT_FLOAT_EQ(progressEvents[1].deliveredAmount, 0.05f);
}

TEST(PumpServiceClassCAudioTest, CriticalCadenceBoundedSnoozeAndHmiPreemption)
{
    // Arrange
    EventDispatcher disp;
    StrictMock<MockPumpDevice> dev;
    InMemoryStorage storage;
    storeUtcTimeZone(storage);
    FakeClock clock{1700035200, 100};
    TestablePumpService svc(disp, dev, storage, clock);

    EXPECT_CALL(dev, init()).Times(1);
    EXPECT_CALL(dev, checkMagneticField()).WillRepeatedly(::testing::Return(MagneticCheckResult::OK));
    svc.init();

    // Non-critical HMI chime plays when no Class C alarm is sounding
    EXPECT_CALL(dev, playAudioTone(AudioTone::HMI_KEY_CLICK)).Times(1);
    disp.dispatch(HmiAudioRequest{AudioTone::HMI_KEY_CLICK});
    svc.flushCommands();

    // Act — raise OCCLUSION_DETECTED fault: immediate stop + CRITICAL_ALARM plays
    EXPECT_CALL(dev, onStopBolusRequest()).Times(1);
    EXPECT_CALL(dev, playAudioTone(AudioTone::CRITICAL_ALARM)).Times(1);
    disp.dispatch(PumpFaultEvent{AnnunciationType::OCCLUSION_DETECTED});
    svc.flushCommands();

    // Act — HMI chime is strictly preempted while CRITICAL alarm is sounding
    disp.dispatch(HmiAudioRequest{AudioTone::HMI_KEY_CLICK});
    disp.dispatch(HmiAudioRequest{AudioTone::CRITICAL_ALARM});
    svc.flushCommands();

    // Act — advance 5 s and tick audio: CRITICAL_ALARM repeats
    clock.advance(AlarmAudioManager::CRITICAL_REPEAT_INTERVAL_SEC);
    EXPECT_CALL(dev, playAudioTone(AudioTone::CRITICAL_ALARM)).Times(1);
    svc.tickAudio();

    // Act — acknowledge alarm: stops buzzer (bounded snooze), lockout remains active
    EXPECT_CALL(dev, stopAudioTone()).Times(1);
    disp.dispatch(AlarmAcknowledge{AnnunciationType::OCCLUSION_DETECTED});
    svc.flushCommands();
    EXPECT_TRUE(svc.getSafetySupervisor().hasFault(FaultLockoutFlags::OCCLUSION));

    // Act — during snooze, HMI key click is allowed for navigating Alarms & Recovery
    EXPECT_CALL(dev, playAudioTone(AudioTone::HMI_KEY_CLICK)).Times(1);
    disp.dispatch(HmiAudioRequest{AudioTone::HMI_KEY_CLICK});
    svc.flushCommands();

    // Act — advance to snooze expiry (120 s): CRITICAL_ALARM automatically resumes
    clock.advance(AlarmAudioManager::CRITICAL_SNOOZE_SEC);
    EXPECT_CALL(dev, playAudioTone(AudioTone::CRITICAL_ALARM)).Times(1);
    svc.tickAudio();

    // Act — explicit ClearOcclusionFault clears lockout and stops buzzer
    EXPECT_CALL(dev, stopAudioTone()).Times(1);
    disp.dispatch(ClearOcclusionFault{});
    svc.flushCommands();
    EXPECT_FALSE(svc.getSafetySupervisor().isFaulted());
}

TEST(PumpServicePersistedLockoutTest, OcclusionAndHardwareFaultsSurviveRebootAndRequireDedicatedClear)
{
    // Arrange
    InMemoryStorage storage;
    storeUtcTimeZone(storage);
    FakeClock clock{1700035200, 100};
    {
        EventDispatcher disp;
        StrictMock<MockPumpDevice> dev;
        allowAudioCalls(dev);
        TestablePumpService svc(disp, dev, storage, clock);
        EXPECT_CALL(dev, init()).Times(1);
        svc.init();

        // Trigger both OCCLUSION and HARDWARE faults (hardware via device callback)
        EXPECT_CALL(dev, onStopBolusRequest()).Times(2);
        disp.dispatch(PumpFaultEvent{AnnunciationType::OCCLUSION_DETECTED});
        svc.flushCommands();
        svc.emitHardwareFault(AnnunciationType::MECHANICAL_ISSUE);
        svc.flushCommands();
        ASSERT_TRUE(svc.getSafetySupervisor().hasFault(FaultLockoutFlags::OCCLUSION));
        ASSERT_TRUE(svc.getSafetySupervisor().hasFault(FaultLockoutFlags::HARDWARE));
    }

    // Act — reboot with fresh PumpService
    EventDispatcher disp2;
    StrictMock<MockPumpDevice> dev2;
    allowAudioCalls(dev2);
    TestablePumpService svc2(disp2, dev2, storage, clock);
    std::vector<PumpAnnunciationStatus> bootAnns;
    disp2.subscribe<PumpAnnunciationStatus>([&](const PumpAnnunciationStatus &a) { bootAnns.push_back(a); });
    EXPECT_CALL(dev2, init()).Times(1);
    svc2.init();
    svc2.getSafetySupervisor().setCalibrated(true);

    // Assert — both faults survived reboot and re-announced on boot
    EXPECT_TRUE(svc2.getSafetySupervisor().hasFault(FaultLockoutFlags::OCCLUSION));
    EXPECT_TRUE(svc2.getSafetySupervisor().hasFault(FaultLockoutFlags::HARDWARE));
    EXPECT_GE(bootAnns.size(), 2U);

    // Act — StorageFaultReset and AlarmAcknowledge MUST NOT clear OCCLUSION or HARDWARE
    disp2.dispatch(AlarmAcknowledge{AnnunciationType::OCCLUSION_DETECTED});
    disp2.dispatch(StorageFaultReset{});
    svc2.flushCommands();
    EXPECT_TRUE(svc2.getSafetySupervisor().hasFault(FaultLockoutFlags::OCCLUSION));
    EXPECT_TRUE(svc2.getSafetySupervisor().hasFault(FaultLockoutFlags::HARDWARE));

    // Act — ClearOcclusionFault clears only OCCLUSION; ClearHardwareFault clears HARDWARE
    disp2.dispatch(ClearOcclusionFault{});
    svc2.flushCommands();
    EXPECT_FALSE(svc2.getSafetySupervisor().hasFault(FaultLockoutFlags::OCCLUSION));
    EXPECT_TRUE(svc2.getSafetySupervisor().hasFault(FaultLockoutFlags::HARDWARE));

    disp2.dispatch(ClearHardwareFault{});
    svc2.flushCommands();
    EXPECT_FALSE(svc2.getSafetySupervisor().isFaulted());
}

TEST_F(PumpServiceTest, ReservoirLowWarningHardEmptyStopAndRetractPlusPrimeClear)
{
    // Arrange
    makePumpReady(25.0f);
    mAnnunciations.clear();

    // Act — deliver 6 U -> remaining 19 U (<= 20 U default low warning)
    EXPECT_CALL(mMockDevice, onBolusRequest(6.0f, mClock.now(), _)).Times(1);
    dispatchAndFlush(BolusRequest{6.0f, mClock.now()});
    mService.emitBolusProgress(BolusProgressUpdate{6.0f, mClock.now(), 6.0f, mClock.now() + 5, true});

    // Assert — RESERVOIR_LOW raised
    bool sawLow = false;
    for (const auto &a : mAnnunciations)
    {
        if (a.annunciation == AnnunciationType::RESERVOIR_LOW && !a.cancel)
        {
            sawLow = true;
        }
    }
    EXPECT_TRUE(sawLow);

    // Act — upfront rejection when requesting more than remaining (19 U)
    mRejections.clear();
    dispatchAndFlush(BolusRequest{19.5f, mClock.now()});
    ASSERT_FALSE(mRejections.empty());
    EXPECT_EQ(mRejections.back().reason, SafetyRejectReason::INSUFFICIENT_RESERVOIR);

    // Act — reservoir hits 0 U during status/bolus -> hard stop + persisted RESERVOIR_EMPTY lockout
    mAnnunciations.clear();
    EXPECT_CALL(mMockDevice, onStopBolusRequest()).Times(1);
    PumpStatus emptyStatus{};
    emptyStatus.reservoirAttached = true;
    emptyStatus.reservoirLevel = SFloat(0.0f);
    emptyStatus.operationalState = OperationalState::READY;
    emptyStatus.primed = true;
    mService.emitStatus(emptyStatus);

    EXPECT_TRUE(mService.getSafetySupervisor().hasFault(FaultLockoutFlags::RESERVOIR_EMPTY));
    EXPECT_EQ(mService.getDeliveryLedger().getLatchedFaults(), FaultLockoutFlags::RESERVOIR_EMPTY);

    // Act — Prime alone WITHOUT Retract does NOT clear RESERVOIR_EMPTY
    EXPECT_CALL(mMockDevice, onPrimeRequest()).Times(1);
    dispatchAndFlush(PrimeRequest{});
    PumpStatus primedNoRetract{};
    primedNoRetract.reservoirAttached = true;
    primedNoRetract.reservoirLevel = SFloat(290.0f);
    primedNoRetract.operationalState = OperationalState::READY;
    primedNoRetract.primed = true;
    mService.emitStatus(primedNoRetract);
    EXPECT_TRUE(mService.getSafetySupervisor().hasFault(FaultLockoutFlags::RESERVOIR_EMPTY));

    // Act — Failed/stopped retract (retractCompleted=false) + Prime MUST NOT clear RESERVOIR_EMPTY
    EXPECT_CALL(mMockDevice, onRetractRequest()).Times(1);
    dispatchAndFlush(RetractRequest{});
    PumpStatus failedRetract{};
    failedRetract.reservoirAttached = true;
    failedRetract.reservoirLevel = SFloat(300.0f);
    failedRetract.operationalState = OperationalState::STANDBY;
    failedRetract.primed = false;
    failedRetract.retractCompleted = false;
    mService.emitStatus(failedRetract);

    EXPECT_CALL(mMockDevice, onPrimeRequest()).Times(1);
    dispatchAndFlush(PrimeRequest{});
    PumpStatus primedAfterFailedRetract{};
    primedAfterFailedRetract.reservoirAttached = true;
    primedAfterFailedRetract.reservoirLevel = SFloat(290.0f);
    primedAfterFailedRetract.operationalState = OperationalState::READY;
    primedAfterFailedRetract.primed = true;
    mService.emitStatus(primedAfterFailedRetract);
    EXPECT_TRUE(mService.getSafetySupervisor().hasFault(FaultLockoutFlags::RESERVOIR_EMPTY));

    // Act — Successful Retract (retractCompleted=true) + Prime clears RESERVOIR_EMPTY lockout
    EXPECT_CALL(mMockDevice, onRetractRequest()).Times(1);
    dispatchAndFlush(RetractRequest{});
    PumpStatus retracted{};
    retracted.reservoirAttached = true;
    retracted.reservoirLevel = SFloat(300.0f);
    retracted.operationalState = OperationalState::STANDBY;
    retracted.primed = false;
    retracted.retractCompleted = true;
    mService.emitStatus(retracted);

    EXPECT_CALL(mMockDevice, onPrimeRequest()).Times(1);
    dispatchAndFlush(PrimeRequest{});
    PumpStatus primedAfterRetract{};
    primedAfterRetract.reservoirAttached = true;
    primedAfterRetract.reservoirLevel = SFloat(290.0f);
    primedAfterRetract.operationalState = OperationalState::READY;
    primedAfterRetract.primed = true;
    mService.emitStatus(primedAfterRetract);

    // Assert — lockout cleared in RAM and persisted ledger
    EXPECT_FALSE(mService.getSafetySupervisor().hasFault(FaultLockoutFlags::RESERVOIR_EMPTY));
    EXPECT_EQ(mService.getDeliveryLedger().getLatchedFaults(), FaultLockoutFlags::NONE);
}

TEST_F(PumpServiceTest, PrimeVolumeIsExcludedFromTherapeuticHourlyCap)
{
    // Arrange — attach 300 U cartridge and prime (consumes 15 U during prime)
    PumpStatus attached{};
    attached.reservoirAttached = true;
    attached.reservoirLevel = SFloat(300.0f);
    attached.operationalState = OperationalState::STANDBY;
    mService.emitStatus(attached);

    EXPECT_CALL(mMockDevice, onPrimeRequest()).Times(1);
    dispatchAndFlush(PrimeRequest{});

    PumpStatus primed{};
    primed.reservoirAttached = true;
    primed.reservoirLevel = SFloat(285.0f);
    primed.operationalState = OperationalState::READY;
    primed.primed = true;
    mService.emitStatus(primed);

    // Assert — prime consumed 15 U of reservoir, but 0 U of therapeutic hourly cap
    EXPECT_FLOAT_EQ(mService.getDeliveryLedger().getDeliveredWithinWindow(mClock.now(), 3600), 0.0f);
    EXPECT_FLOAT_EQ(mService.getSafetySupervisor().getReservoirLevelUnits(), 285.0f);

    // Act — full 15 U single bolus is still allowed under 20 U hourly cap
    EXPECT_CALL(mMockDevice, onBolusRequest(15.0f, mClock.now(), _)).Times(1);
    dispatchAndFlush(BolusRequest{15.0f, mClock.now()});
}

TEST(PumpServiceVirtualDeviceTest, VirtualBuzzerTracksPlayAndStopState)
{
    // Arrange
    EventDispatcher disp;
    InMemoryStorage storage;
    storeUtcTimeZone(storage);
    FakeClock clock{1700035200, 10};
    struct DummyCb : IPumpDeviceCallback
    {
        void pumpStatusUpdate(const PumpStatus &) override {}
        void bolusProgressUpdate(const BolusProgressUpdate &) override {}
    } cb;
    VirtualPumpDevice dev(cb);

    // Act & Assert
    EXPECT_EQ(dev.getActiveAudioTone(), AudioTone::NONE);
    dev.playAudioTone(AudioTone::CRITICAL_ALARM);
    EXPECT_EQ(dev.getActiveAudioTone(), AudioTone::CRITICAL_ALARM);
    EXPECT_EQ(dev.getAudioPlayCount(), 1U);
    dev.stopAudioTone();
    EXPECT_EQ(dev.getActiveAudioTone(), AudioTone::NONE);
}

TEST(PumpServiceClassCAudioTest, ExternalPowerServiceBatteryAlarmDrivesAudioRepeatsAckAndRecovery)
{
    // Arrange
    EventDispatcher disp;
    StrictMock<MockPumpDevice> dev;
    InMemoryStorage storage;
    storeUtcTimeZone(storage);
    FakeClock clock{1700035200, 100};
    TestablePumpService svc(disp, dev, storage, clock);

    EXPECT_CALL(dev, init()).Times(1);
    EXPECT_CALL(dev, checkMagneticField()).WillRepeatedly(::testing::Return(MagneticCheckResult::OK));
    svc.init();

    // Act — PowerService raises BATTERY_EMPTY directly on EventDispatcher
    EXPECT_CALL(dev, playAudioTone(AudioTone::CRITICAL_ALARM)).Times(1);
    disp.dispatch(PumpAnnunciationStatus{AnnunciationType::BATTERY_EMPTY, false});
    svc.flushCommands();

    // Act — repeats after 5 s
    clock.advance(AlarmAudioManager::CRITICAL_REPEAT_INTERVAL_SEC);
    EXPECT_CALL(dev, playAudioTone(AudioTone::CRITICAL_ALARM)).Times(1);
    svc.tickAudio();

    // Act — user acknowledges (snoozes)
    EXPECT_CALL(dev, stopAudioTone()).Times(1);
    disp.dispatch(AlarmAcknowledge{AnnunciationType::BATTERY_EMPTY});
    svc.flushCommands();

    // Act — PowerService clears BATTERY_EMPTY on charger/battery recovery
    disp.dispatch(PumpAnnunciationStatus{AnnunciationType::BATTERY_EMPTY, true});
    svc.flushCommands();

    // Assert — after 150 s (past 120 s snooze), no alarm resumes
    clock.advance(150);
    svc.tickAudio();
}

TEST(PumpServiceClassCAudioTest, TransientUsbAbortAndRebootReconcileDoNotResumeAfterSnooze)
{
    // Arrange — Case 1: USB abort -> Ack -> unplug
    EventDispatcher disp;
    StrictMock<MockPumpDevice> dev;
    InMemoryStorage storage;
    storeUtcTimeZone(storage);
    FakeClock clock{1700035200, 100};
    TestablePumpService svc(disp, dev, storage, clock);

    EXPECT_CALL(dev, init()).Times(1);
    EXPECT_CALL(dev, checkMagneticField()).WillRepeatedly(::testing::Return(MagneticCheckResult::OK));
    svc.init();

    PumpStatus ready{};
    ready.reservoirAttached = true;
    ready.reservoirLevel = SFloat(150.0f);
    ready.operationalState = OperationalState::READY;
    ready.primed = true;
    ready.calibrated = true;
    svc.emitStatus(ready);

    EXPECT_CALL(dev, onBolusRequest(2.0f, clock.now(), _)).Times(1);
    disp.dispatch(BolusRequest{2.0f, clock.now()});
    svc.flushCommands();

    // USB connects during active bolus -> stops bolus & sounds CRITICAL_ALARM
    EXPECT_CALL(dev, onStopBolusRequest()).Times(1);
    EXPECT_CALL(dev, playAudioTone(AudioTone::CRITICAL_ALARM)).Times(1);
    disp.dispatch(UsbConnectionStateChanged{true});
    svc.flushCommands();

    // User Acks while USB connected, then unplugs USB
    EXPECT_CALL(dev, stopAudioTone()).Times(1);
    disp.dispatch(AlarmAcknowledge{AnnunciationType::SYSTEM_ISSUE});
    svc.flushCommands();

    disp.dispatch(UsbConnectionStateChanged{false});
    svc.flushCommands();

    // Advance past 120 s snooze: must NOT resume audio
    clock.advance(150);
    svc.tickAudio();

    // Case 2: Reboot reconciliation transient SYSTEM_ISSUE -> Ack clears audio permanently
    EXPECT_CALL(dev, playAudioTone(AudioTone::CRITICAL_ALARM)).Times(1);
    disp.dispatch(PumpAnnunciationStatus{AnnunciationType::SYSTEM_ISSUE, false});
    svc.flushCommands();
    EXPECT_CALL(dev, stopAudioTone()).Times(1);
    disp.dispatch(AlarmAcknowledge{AnnunciationType::SYSTEM_ISSUE});
    svc.flushCommands();

    clock.advance(150);
    svc.tickAudio();
}

TEST(PumpServiceClassCAudioTest, BasalTickDuringOcclusionSnoozeDoesNotResetSnooze)
{
    // Arrange
    EventDispatcher disp;
    StrictMock<MockPumpDevice> dev;
    InMemoryStorage storage;
    storeUtcTimeZone(storage);
    FakeClock clock{1700035200, 100};
    TestablePumpService svc(disp, dev, storage, clock);

    EXPECT_CALL(dev, init()).Times(1);
    EXPECT_CALL(dev, checkMagneticField()).WillRepeatedly(::testing::Return(MagneticCheckResult::OK));
    svc.init();

    PumpStatus ready{};
    ready.reservoirAttached = true;
    ready.reservoirLevel = SFloat(150.0f);
    ready.operationalState = OperationalState::READY;
    ready.primed = true;
    ready.calibrated = true;
    svc.emitStatus(ready);

    BasalProfile profile{};
    profile.segmentCount = 1U;
    profile.segments[0] = BasalSegment{0U, 3.0f};
    disp.dispatch(BasalProfileUpdate{profile});
    svc.flushCommands();
    svc.tickBasal(); // anchor

    // Raise OCCLUSION and acknowledge (snooze for 120 s)
    EXPECT_CALL(dev, onStopBolusRequest()).Times(1);
    EXPECT_CALL(dev, playAudioTone(AudioTone::CRITICAL_ALARM)).Times(1);
    disp.dispatch(PumpFaultEvent{AnnunciationType::OCCLUSION_DETECTED});
    svc.flushCommands();

    EXPECT_CALL(dev, stopAudioTone()).Times(1);
    disp.dispatch(AlarmAcknowledge{AnnunciationType::OCCLUSION_DETECTED});
    svc.flushCommands();

    // Act — 60 s later, scheduled basal tick is rejected for OCCLUSION_DETECTED: MUST NOT restart buzzer!
    clock.advance(60);
    svc.tickBasal();
    svc.tickAudio();

    // Act — at 120 s total elapsed, bounded snooze expires and CRITICAL_ALARM resumes
    clock.advance(60);
    EXPECT_CALL(dev, playAudioTone(AudioTone::CRITICAL_ALARM)).Times(1);
    svc.tickAudio();
}

TEST(PumpServicePersistedLockoutTest, HardwareFaultIsNotDroppedWhenCommandQueueIsSaturated)
{
    // Arrange — dedicated workqueue blocked so command queue fills to capacity
    static K_THREAD_STACK_DEFINE(sFaultQueueStack, 4096U);
    struct k_work_q wq = {};
    k_work_queue_init(&wq);
    k_work_queue_start(&wq, sFaultQueueStack, K_THREAD_STACK_SIZEOF(sFaultQueueStack), 5, nullptr);

    EventDispatcher disp;
    StrictMock<MockPumpDevice> dev;
    allowAudioCalls(dev);
    InMemoryStorage storage;
    storeUtcTimeZone(storage);
    FakeClock clock{1700035200, 100};
    TestablePumpService svc(disp, dev, storage, clock, wq);

    EXPECT_CALL(dev, init()).Times(1);
    EXPECT_CALL(dev, checkMagneticField()).WillRepeatedly(::testing::Return(MagneticCheckResult::OK));
    svc.init();

    PumpStatus ready{};
    ready.reservoirAttached = true;
    ready.reservoirLevel = SFloat(150.0f);
    ready.operationalState = OperationalState::READY;
    ready.primed = true;
    ready.calibrated = true;
    svc.emitStatus(ready);

    struct k_sem started = {};
    struct k_sem release = {};
    k_sem_init(&started, 0, 1);
    k_sem_init(&release, 0, 1);
    BlockerWork blocker{};
    blocker.started = &started;
    blocker.release = &release;
    k_work_init(&blocker.work, [](struct k_work *work) {
        auto *b = CONTAINER_OF(work, BlockerWork, work);
        k_sem_give(b->started);
        k_sem_take(b->release, K_SECONDS(5));
    });
    k_work_submit_to_queue(&wq, &blocker.work);
    ASSERT_EQ(k_sem_take(&started, K_SECONDS(2)), 0);

    // Saturate the command queue completely
    for (size_t i = 0U; i < TestablePumpService::COMMAND_QUEUE_DEPTH; ++i)
    {
        disp.dispatch(BolusRequest{1.0f, clock.now()});
    }

    // Act — hardware fault arrives while command queue is full
    EXPECT_CALL(dev, onStopBolusRequest()).Times(1);
    svc.emitHardwareFault(AnnunciationType::MECHANICAL_ISSUE);

    // Release workqueue and flush
    k_sem_give(&release);
    svc.flushCommands();

    // Assert — fault was NOT dropped, zero boluses delivered, persisted in ledger
    EXPECT_TRUE(svc.getSafetySupervisor().hasFault(FaultLockoutFlags::HARDWARE));
    EXPECT_EQ(svc.getDeliveryLedger().getLatchedFaults(), FaultLockoutFlags::HARDWARE);
}

TEST_F(PumpServiceTest, FaultPersistenceFailureRetainsLockoutAndSurfacesStorageFault)
{
    // Arrange
    makePumpReady(25.0f);

    // Case 1: Storage write fails when hitting 0 U -> both RESERVOIR_EMPTY and STORAGE latched
    mStorage.setFailAllWrites(true);
    EXPECT_CALL(mMockDevice, onStopBolusRequest()).Times(1);
    PumpStatus emptyStatus{};
    emptyStatus.reservoirAttached = true;
    emptyStatus.reservoirLevel = SFloat(0.0f);
    emptyStatus.operationalState = OperationalState::READY;
    emptyStatus.primed = true;
    mService.emitStatus(emptyStatus);

    EXPECT_TRUE(mService.getSafetySupervisor().hasFault(FaultLockoutFlags::RESERVOIR_EMPTY));
    EXPECT_TRUE(mService.getSafetySupervisor().hasFault(FaultLockoutFlags::STORAGE));

    // Recover storage & clear STORAGE fault (persisting RESERVOIR_EMPTY on retry)
    mStorage.setFailAllWrites(false);
    dispatchAndFlush(StorageFaultReset{});
    EXPECT_FALSE(mService.getSafetySupervisor().hasFault(FaultLockoutFlags::STORAGE));
    EXPECT_TRUE(mService.getSafetySupervisor().hasFault(FaultLockoutFlags::RESERVOIR_EMPTY));

    // Case 2: Retract succeeds, then storage write fails during Prime clear -> RESERVOIR_EMPTY retained!
    EXPECT_CALL(mMockDevice, onRetractRequest()).Times(1);
    dispatchAndFlush(RetractRequest{});
    PumpStatus retracted{};
    retracted.reservoirAttached = true;
    retracted.reservoirLevel = SFloat(300.0f);
    retracted.operationalState = OperationalState::STANDBY;
    retracted.primed = false;
    retracted.retractCompleted = true;
    mService.emitStatus(retracted);

    EXPECT_CALL(mMockDevice, onPrimeRequest()).Times(1);
    dispatchAndFlush(PrimeRequest{});
    mStorage.setFailAllWrites(true);
    PumpStatus primed{};
    primed.reservoirAttached = true;
    primed.reservoirLevel = SFloat(290.0f);
    primed.operationalState = OperationalState::READY;
    primed.primed = true;
    mService.emitStatus(primed);

    // Assert — RESERVOIR_EMPTY MUST NOT clear when durable storage write failed
    EXPECT_TRUE(mService.getSafetySupervisor().hasFault(FaultLockoutFlags::RESERVOIR_EMPTY));
    EXPECT_TRUE(mService.getSafetySupervisor().hasFault(FaultLockoutFlags::STORAGE));
    mStorage.setFailAllWrites(false);
}

TEST(PumpServicePersistedLockoutTest, StorageFaultResetFlushesDirtyFaultMaskBeforeReboot)
{
    // Arrange
    InMemoryStorage storage;
    storeUtcTimeZone(storage);
    FakeClock clock{1700035200, 100};
    {
        EventDispatcher disp;
        StrictMock<MockPumpDevice> dev;
        allowAudioCalls(dev);
        TestablePumpService svc(disp, dev, storage, clock);
        EXPECT_CALL(dev, init()).Times(1);
        svc.init();

        // Fail writes during MECHANICAL_ISSUE callback -> HARDWARE latched in RAM, STORAGE latched, dirty flag set
        storage.setFailAllWrites(true);
        EXPECT_CALL(dev, onStopBolusRequest()).Times(1);
        svc.emitHardwareFault(AnnunciationType::MECHANICAL_ISSUE);
        svc.flushCommands();
        ASSERT_TRUE(svc.getSafetySupervisor().hasFault(FaultLockoutFlags::HARDWARE));
        ASSERT_TRUE(svc.getSafetySupervisor().hasFault(FaultLockoutFlags::STORAGE));

        // Act — restore writes and dispatch StorageFaultReset WITHOUT any further status updates
        storage.setFailAllWrites(false);
        disp.dispatch(StorageFaultReset{});
        svc.flushCommands();
        EXPECT_FALSE(svc.getSafetySupervisor().hasFault(FaultLockoutFlags::STORAGE));
        EXPECT_TRUE(svc.getSafetySupervisor().hasFault(FaultLockoutFlags::HARDWARE));
    }

    // Assert — immediate reboot sees persisted HARDWARE mask in flash
    DeliveryLedger reloaded(storage);
    ASSERT_EQ(reloaded.init(), 0);
    EXPECT_EQ(reloaded.getLatchedFaults(), FaultLockoutFlags::HARDWARE);
}

TEST(PumpServicePersistedLockoutTest, BootReconciliationRunsWhilePersistedHardwareLockoutIsActive)
{
    // Arrange — seed 2 U in-flight bolus at 150 U + persisted HARDWARE lockout
    InMemoryStorage storage;
    storeUtcTimeZone(storage);
    FakeClock clock{1700035200, 100};
    {
        DeliveryLedger setup(storage);
        ASSERT_EQ(setup.init(), 0);
        PlungerState ps{};
        ps.reservoirAttached = true;
        ps.reservoirKnown = true;
        ps.reservoirUnits = 150.0f;
        ps.primed = true;
        ASSERT_EQ(setup.savePlungerState(ps), 0);
        ASSERT_EQ(setup.beginDelivery(DeliveryKind::BOLUS, 2.0f, 150.0f, clock.now()), 0);
        ASSERT_EQ(setup.saveLatchedFaults(FaultLockoutFlags::HARDWARE), 0);
    }

    // Act — boot with persisted HARDWARE lockout, then receive first STANDBY reading (149 U)
    EventDispatcher disp;
    StrictMock<MockPumpDevice> dev;
    allowAudioCalls(dev);
    TestablePumpService svc(disp, dev, storage, clock);
    std::vector<PumpAnnunciationStatus> anns;
    disp.subscribe<PumpAnnunciationStatus>([&](const PumpAnnunciationStatus &a) { anns.push_back(a); });

    EXPECT_CALL(dev, init()).Times(1);
    EXPECT_CALL(dev, checkMagneticField()).WillRepeatedly(::testing::Return(MagneticCheckResult::OK));
    svc.init();
    ASSERT_TRUE(svc.getSafetySupervisor().hasFault(FaultLockoutFlags::HARDWARE));
    ASSERT_TRUE(svc.getDeliveryLedger().hasPendingReconciliation());

    PumpStatus bootStatus{};
    bootStatus.reservoirAttached = true;
    bootStatus.reservoirLevel = SFloat(149.0f);
    bootStatus.operationalState = OperationalState::STANDBY;
    bootStatus.primed = true;
    bootStatus.calibrated = true;
    svc.emitStatus(bootStatus);

    // Assert — in-flight delivery reconciled immediately while HARDWARE lockout stays active
    EXPECT_FALSE(svc.getDeliveryLedger().hasPendingReconciliation());
    EXPECT_TRUE(svc.getSafetySupervisor().hasFault(FaultLockoutFlags::HARDWARE));
    bool sawReconcileAlert = false;
    for (const auto &a : anns)
    {
        if (a.annunciation == AnnunciationType::SYSTEM_ISSUE && !a.cancel)
        {
            sawReconcileAlert = true;
        }
    }
    EXPECT_TRUE(sawReconcileAlert);

    // Act — clear HARDWARE fault and deliver a new bolus (must NOT fail with -EBUSY)
    disp.dispatch(ClearHardwareFault{});
    svc.flushCommands();
    EXPECT_FALSE(svc.getSafetySupervisor().isFaulted());

    clock.advance(10);
    EXPECT_CALL(dev, onBolusRequest(1.0f, clock.now(), _)).Times(1);
    disp.dispatch(BolusRequest{1.0f, clock.now()});
    svc.flushCommands();
}

TEST(PumpServiceClassCAudioTest, MixedCauseSystemIssuePreservesUnackedRebootNoticeAndClearsOnUnplugAfterAck)
{
    // Arrange — Case 1: Reboot reconciliation SYSTEM_ISSUE + USB rejection -> unplug WITHOUT Ack
    InMemoryStorage storage1;
    storeUtcTimeZone(storage1);
    FakeClock clock1{1700035200, 100};
    {
        DeliveryLedger setup(storage1);
        ASSERT_EQ(setup.init(), 0);
        ASSERT_EQ(setup.beginDelivery(DeliveryKind::BOLUS, 2.0f, 150.0f, clock1.now()), 0);
    }

    EventDispatcher disp1;
    StrictMock<MockPumpDevice> dev1;
    TestablePumpService svc1(disp1, dev1, storage1, clock1);
    std::vector<PumpAnnunciationStatus> anns1;
    disp1.subscribe<PumpAnnunciationStatus>([&](const PumpAnnunciationStatus &a) { anns1.push_back(a); });

    EXPECT_CALL(dev1, init()).Times(1);
    svc1.init();

    // Trigger boot reconciliation SYSTEM_ISSUE
    EXPECT_CALL(dev1, playAudioTone(AudioTone::CRITICAL_ALARM)).Times(1);
    PumpStatus st1{};
    st1.reservoirAttached = true;
    st1.reservoirLevel = SFloat(149.0f);
    st1.operationalState = OperationalState::READY;
    st1.primed = true;
    svc1.emitStatus(st1);

    // Attach USB -> bolus rejected with USB_WEAR_INTERLOCK -> unplug WITHOUT Ack
    disp1.dispatch(UsbConnectionStateChanged{true});
    svc1.flushCommands();
    disp1.dispatch(BolusRequest{1.0f, clock1.now()});
    svc1.flushCommands();
    anns1.clear();
    disp1.dispatch(UsbConnectionStateChanged{false});
    svc1.flushCommands();

    // Assert — blanket SYSTEM_ISSUE cancel MUST NOT be emitted while reboot notice is unacknowledged
    for (const auto &a : anns1)
    {
        EXPECT_FALSE(a.annunciation == AnnunciationType::SYSTEM_ISSUE && a.cancel);
    }
    EXPECT_TRUE(svc1.getAlarmAudioManager().isTracking(AnnunciationType::SYSTEM_ISSUE));

    // Arrange — Case 2: Reboot notice -> attach USB -> Ack -> unplug (with no USB rejection)
    InMemoryStorage storage2;
    storeUtcTimeZone(storage2);
    FakeClock clock2{1700035200, 100};
    {
        DeliveryLedger setup(storage2);
        ASSERT_EQ(setup.init(), 0);
        ASSERT_EQ(setup.beginDelivery(DeliveryKind::BOLUS, 2.0f, 150.0f, clock2.now()), 0);
    }

    EventDispatcher disp2;
    StrictMock<MockPumpDevice> dev2;
    TestablePumpService svc2(disp2, dev2, storage2, clock2);
    EXPECT_CALL(dev2, init()).Times(1);
    svc2.init();
    svc2.getSafetySupervisor().setCalibrated(true);

    EXPECT_CALL(dev2, playAudioTone(AudioTone::CRITICAL_ALARM)).Times(1);
    svc2.emitStatus(st1);

    disp2.dispatch(UsbConnectionStateChanged{true});
    svc2.flushCommands();
    EXPECT_CALL(dev2, stopAudioTone()).Times(1);
    disp2.dispatch(AlarmAcknowledge{AnnunciationType::SYSTEM_ISSUE});
    svc2.flushCommands();
    disp2.dispatch(UsbConnectionStateChanged{false});
    svc2.flushCommands();

    // Assert — after 150 s past snooze, NO critical tone resumes
    clock2.advance(150);
    svc2.tickAudio();
    EXPECT_FALSE(svc2.getAlarmAudioManager().isTracking(AnnunciationType::SYSTEM_ISSUE));
}

TEST(PumpServiceClassCAudioTest, ReservoirReattachmentClearsReservoirIssueAudioSoSnoozeDoesNotResume)
{
    // Arrange
    EventDispatcher disp;
    StrictMock<MockPumpDevice> dev;
    InMemoryStorage storage;
    storeUtcTimeZone(storage);
    FakeClock clock{1700035200, 100};
    TestablePumpService svc(disp, dev, storage, clock);

    EXPECT_CALL(dev, init()).Times(1);
    EXPECT_CALL(dev, checkMagneticField()).WillRepeatedly(::testing::Return(MagneticCheckResult::OK));
    svc.init();
    svc.getSafetySupervisor().setCalibrated(true);

    // Detached reservoir -> bolus rejected with RESERVOIR_ISSUE -> CRITICAL_ALARM sounds
    EXPECT_CALL(dev, playAudioTone(AudioTone::CRITICAL_ALARM)).Times(1);
    disp.dispatch(BolusRequest{1.0f, clock.now()});
    svc.flushCommands();

    // Ack snoozes audio
    EXPECT_CALL(dev, stopAudioTone()).Times(1);
    disp.dispatch(AlarmAcknowledge{AnnunciationType::RESERVOIR_ISSUE});
    svc.flushCommands();

    // Act — reattach reservoir with 140 U -> clears RESERVOIR_ISSUE in audio consumer
    PumpStatus reattached{};
    reattached.reservoirAttached = true;
    reattached.reservoirLevel = SFloat(140.0f);
    reattached.operationalState = OperationalState::STANDBY;
    reattached.primed = false;
    svc.emitStatus(reattached);

    // Assert — advance 150 s past snooze: NO second critical tone plays
    clock.advance(150);
    svc.tickAudio();
    EXPECT_FALSE(svc.getAlarmAudioManager().isTracking(AnnunciationType::RESERVOIR_ISSUE));
}

TEST_F(PumpServiceTest, UsbAttachStopsActiveBolusImmediatelyEvenWhenWorkerStalledAndRapidlyDetached)
{
    // Arrange
    makePumpReady(150.0f);
    EXPECT_CALL(mMockDevice, onBolusRequest(2.0f, mClock.now(), _)).Times(1);
    dispatchAndFlush(BolusRequest{2.0f, mClock.now()});

    // Act — prevent worker from running while rapid attach -> detach occurs
    int stopCalls = 0;
    EXPECT_CALL(mMockDevice, onStopBolusRequest()).WillOnce([&]() { ++stopCalls; });

    k_sched_lock();
    mDispatcher.dispatch(UsbConnectionStateChanged{true});
    const int stopCallsAtAttach = stopCalls;
    mDispatcher.dispatch(UsbConnectionStateChanged{false});
    k_sched_unlock();
    mService.flushCommands();

    // Assert — stop fired synchronously on attach before worker ran or USB detached
    EXPECT_EQ(stopCallsAtAttach, 1);
    EXPECT_EQ(stopCalls, 1);
}

TEST_F(PumpServiceTest, SafetyLimitsUpdateRejectedWhileBolusInFlight)
{
    // Arrange — start a 10 U bolus under Adult limits
    makePumpReady(150.0f);
    EXPECT_CALL(mMockDevice, onBolusRequest(10.0f, mClock.now(), _)).Times(1);
    dispatchAndFlush(BolusRequest{10.0f, mClock.now()});
    ASSERT_EQ(mService.getSafetySupervisor().getActiveMode(), PumpActiveMode::DELIVERING_BOLUS);

    std::vector<SafetyRejectionEvent> rejections;
    mDispatcher.subscribe<SafetyRejectionEvent>([&](const SafetyRejectionEvent &ev) { rejections.push_back(ev); });

    // Act — attempt to switch to Child limits (3 U single, 5 U hourly) while bolus is in flight
    SafetyLimits child = SafetyLimits::defaultsFor(PatientType::CHILD);
    dispatchAndFlush(SafetyLimitsUpdate{child});

    // Assert — rejected with PUMP_BUSY and Adult limits remain intact
    ASSERT_EQ(rejections.size(), 1U);
    EXPECT_EQ(rejections[0].reason, SafetyRejectReason::PUMP_BUSY);
    EXPECT_EQ(mService.getSafetySupervisor().getLimits().patientType, PatientType::ADULT);
    EXPECT_FLOAT_EQ(mService.getSafetySupervisor().getLimits().maxSingleBolusUnits, 15.0f);
}

TEST_F(PumpServiceTest, RequestPumpStateReconcilesClockJumpImmediately)
{
    // Arrange — record a 3 U delivery and start an active TBR
    makePumpReady(150.0f);
    const time_t t0 = mClock.now();
    EXPECT_CALL(mMockDevice, onBolusRequest(3.0f, t0, _)).Times(1);
    dispatchAndFlush(BolusRequest{3.0f, t0});
    mService.emitBolusProgress(BolusProgressUpdate{3.0f, t0, 3.0f, t0, true, DeliveryKind::BOLUS});
    mService.flushCommands();

    dispatchAndFlush(TempBasalRequest{1.5f, 60U, t0});

    std::vector<PumpTherapySnapshot> snapshots;
    std::vector<PumpAnnunciationStatus> annunciations;
    mDispatcher.subscribe<PumpTherapySnapshot>([&](const PumpTherapySnapshot &snap) { snapshots.push_back(snap); });
    mDispatcher.subscribe<PumpAnnunciationStatus>(
        [&](const PumpAnnunciationStatus &ann) { annunciations.push_back(ann); });

    // Act — jump wall clock +2h without advancing uptime, then dispatch RequestPumpState
    mClock.jumpWallClock(7200);
    dispatchAndFlush(RequestPumpState{});

    // Assert — snapshot immediately reflects shifted 3 U 1h total, latched jump, and canceled TBR
    ASSERT_FALSE(snapshots.empty());
    const PumpTherapySnapshot &snap = snapshots.back();
    EXPECT_TRUE(snap.clockJumpLatched);
    EXPECT_FALSE(snap.activeTbr.active);
    EXPECT_NEAR(snap.deliveredLastHourUnits, 3.0f, 1e-2f);

    bool sawDateTimeIssue = false;
    bool sawTbrCanceled = false;
    for (const auto &ann : annunciations)
    {
        if (ann.annunciation == AnnunciationType::DATE_TIME_ISSUE && !ann.cancel)
        {
            sawDateTimeIssue = true;
        }
        if (ann.annunciation == AnnunciationType::TBR_OVER && !ann.cancel)
        {
            sawTbrCanceled = true;
        }
    }
    EXPECT_TRUE(sawDateTimeIssue);
    EXPECT_TRUE(sawTbrCanceled);
}

TEST_F(PumpServiceTest, UncalibratedStatusBlocksTherapyUntilCalibrationPassesAndLogsIdsHistory)
{
    // Arrange — fresh uncalibrated unit
    PumpStatus uncal{};
    uncal.reservoirAttached = true;
    uncal.reservoirLevel = SFloat(200.0f);
    uncal.operationalState = OperationalState::STANDBY;
    uncal.calibrated = false;
    mService.emitStatus(uncal);

    // Act — prime and bolus rejected with NOT_CALIBRATED, retract allowed
    dispatchAndFlush(PrimeRequest{});
    ASSERT_FALSE(mRejections.empty());
    EXPECT_EQ(mRejections.back().reason, SafetyRejectReason::NOT_CALIBRATED);

    EXPECT_CALL(mMockDevice, onRetractRequest()).Times(1);
    dispatchAndFlush(RetractRequest{});

    // Complete retract + calibration -> calibrated=true
    PumpStatus calDone{};
    calDone.reservoirAttached = true;
    calDone.reservoirLevel = SFloat(200.0f);
    calDone.operationalState = OperationalState::STANDBY;
    calDone.retractCompleted = true;
    calDone.calibrated = true;
    mService.emitStatus(calDone);

    // Prime and deliver bolus + start/cancel TBR -> verify IDS history records
    makePumpReady(200.0f);
    const time_t t0 = mClock.now();
    EXPECT_CALL(mMockDevice, onBolusRequest(2.5f, t0, _)).Times(1);
    dispatchAndFlush(BolusRequest{2.5f, t0});
    mService.emitBolusProgress(BolusProgressUpdate{2.5f, t0, 2.5f, t0, true, DeliveryKind::BOLUS});
    mService.flushCommands();

    dispatchAndFlush(TempBasalRequest{1.5f, 30U, t0});
    dispatchAndFlush(CancelTempBasal{});

    // Assert — log contains REFERENCE_TIME, BOLUS_PROGRAMMED, BOLUS_DELIVERED, TBR_STARTED, TBR_ENDED
    bool sawRefTime = false;
    bool sawBolusProg = false;
    bool sawBolusDeliv = false;
    bool sawTbrStart = false;
    bool sawTbrEnd = false;
    const size_t count = mService.getDeliveryLedger().getLogCount();
    for (size_t i = 0U; i < count; ++i)
    {
        LedgerLogEntry entry{};
        ASSERT_TRUE(mService.getDeliveryLedger().getLogEntry(i, entry));
        sawRefTime = sawRefTime || (entry.type == LedgerEventType::REFERENCE_TIME);
        sawBolusProg = sawBolusProg || (entry.type == LedgerEventType::BOLUS_PROGRAMMED);
        sawBolusDeliv = sawBolusDeliv || (entry.type == LedgerEventType::BOLUS_DELIVERED);
        sawTbrStart = sawTbrStart || (entry.type == LedgerEventType::TBR_STARTED);
        sawTbrEnd = sawTbrEnd || (entry.type == LedgerEventType::TBR_ENDED);
    }
    EXPECT_TRUE(sawRefTime);
    EXPECT_TRUE(sawBolusProg);
    EXPECT_TRUE(sawBolusDeliv);
    EXPECT_TRUE(sawTbrStart);
    EXPECT_TRUE(sawTbrEnd);
}

TEST_F(PumpServiceTest, StopAndUsbAttachDuringBolusProgrammedLogWritePreventDeviceStart)
{
    // Case 1: StopBolus arrives during the lg00 write in beginDeliveryLocked -> 0 onBolusRequest calls
    makePumpReady(200.0f);
    bool injectedStop = false;
    mStorage.setOnWrite([&](uint32_t key) {
        if (!injectedStop && key == StorageKey::LOG_PAGE_BASE)
        {
            injectedStop = true;
            mDispatcher.dispatch(StopBolus{});
        }
    });

    EXPECT_CALL(mMockDevice, onBolusRequest(_, _, _)).Times(0);
    EXPECT_CALL(mMockDevice, onStopBolusRequest()).Times(::testing::AtLeast(1));
    dispatchAndFlush(BolusRequest{2.0f, mClock.now()});
    mStorage.setOnWrite(nullptr);

    EXPECT_TRUE(injectedStop);
    EXPECT_FALSE(mService.getDeliveryLedger().hasPendingReconciliation());
    EXPECT_EQ(mService.getSafetySupervisor().getActiveMode(), PumpActiveMode::IDLE);

    // Case 2: USB attach arrives during the lg00 write in beginDeliveryLocked -> 0 onBolusRequest calls
    bool injectedUsb = false;
    mStorage.setOnWrite([&](uint32_t key) {
        if (!injectedUsb && key == StorageKey::LOG_PAGE_BASE)
        {
            injectedUsb = true;
            mDispatcher.dispatch(UsbConnectionStateChanged{true});
        }
    });

    EXPECT_CALL(mMockDevice, onBolusRequest(_, _, _)).Times(0);
    dispatchAndFlush(BolusRequest{2.0f, mClock.now()});
    mStorage.setOnWrite(nullptr);

    EXPECT_TRUE(injectedUsb);
    EXPECT_FALSE(mService.getDeliveryLedger().hasPendingReconciliation());
    EXPECT_EQ(mService.getSafetySupervisor().getActiveMode(), PumpActiveMode::IDLE);
}

namespace
{
    constexpr time_t SUMMER_NIGHT = 1814572800; // 2027-07-03 00:00 UTC, Amsterdam 02:00

    class PumpServiceTimeTest : public PumpServiceTest
    {
    protected:
        std::optional<PumpTherapySnapshot> mSnapshot;

        void SetUp() override
        {
            mClock.set(SUMMER_NIGHT);
            PumpServiceTest::SetUp();
            ASSERT_TRUE(mDispatcher.subscribe<PumpTherapySnapshot>(
                [this](const PumpTherapySnapshot &snapshot) { mSnapshot = snapshot; }));
            BasalProfile profile{};
            profile.segmentCount = 2U;
            profile.segments[0] = BasalSegment{0U, 0.6f};
            profile.segments[1] = BasalSegment{120U, 1.2f};
            dispatchAndFlush(BasalProfileUpdate{profile});
            dispatchAndFlush(RequestPumpState{}); // The pump has seen a valid clock
            dispatchAndFlush(SetTimeZone{placeSetting("Europe/Amsterdam")});
            ASSERT_TRUE(mSnapshot.has_value());
        }

        size_t countOffsetChanges()
        {
            size_t count = 0U;
            const DeliveryLedger &ledger = mService.getDeliveryLedger();
            for (size_t i = 0U; i < ledger.getLogCount(); ++i)
            {
                LedgerLogEntry entry{};
                EXPECT_TRUE(ledger.getLogEntry(i, entry));
                count +=
                    (entry.type == LedgerEventType::REFERENCE_TIME && entry.code == ReferenceTimeCode::OFFSET_CHANGED)
                        ? 1U
                        : 0U;
            }
            return count;
        }
    };
} // namespace

TEST_F(PumpServiceTimeTest, timeZone_Should_MoveTheBasalSchedule_WithoutBlockingDelivery)
{
    // Arrange
    makePumpReady();
    EXPECT_FLOAT_EQ(mSnapshot->scheduledBasalRateUph, 1.2f);

    // Act
    dispatchAndFlush(SetTimeZone{placeSetting("America/New_York")});

    // Assert
    EXPECT_FLOAT_EQ(mSnapshot->scheduledBasalRateUph, 1.2f); // 20:00
    dispatchAndFlush(SetTimeZone{placeSetting("Europe/London")});
    EXPECT_FLOAT_EQ(mSnapshot->scheduledBasalRateUph, 0.6f); // 01:00
    EXPECT_FALSE(mSnapshot->clockJumpLatched);
    EXPECT_TRUE(mSnapshot->deliveryReady);
    EXPECT_GE(countOffsetChanges(), 2U);
}

TEST_F(PumpServiceTimeTest, dstChange_Should_KeepDeliveringAndBeLogged)
{
    // Arrange
    constexpr time_t AUTUMN_CHANGE = 1824944400; // 2027-10-31 01:00 UTC
    mClock.set(AUTUMN_CHANGE - 60);
    dispatchAndFlush(RequestPumpState{});
    dispatchAndFlush(ClockJumpAcknowledge{});
    makePumpReady();
    const size_t before = countOffsetChanges();
    EXPECT_CALL(mMockDevice, onBolusRequest(_, _, _)).Times(::testing::AnyNumber());

    // Act
    mService.tickBasal();
    mClock.advance(60);
    mService.tickBasal();

    // Assert
    EXPECT_EQ(countOffsetChanges(), before + 1U);
    EXPECT_FALSE(mSnapshot->clockJumpLatched);
    EXPECT_TRUE(mSnapshot->deliveryReady);
}

TEST_F(PumpServiceTimeTest, setClock_Should_SetTheTimeAtOnce_AndStillDetectAJump)
{
    // Act
    mDispatcher.dispatch(SetClock{SUMMER_NIGHT + 7200});
    const time_t readBack = mClock.now();
    mService.flushCommands();

    // Assert
    EXPECT_EQ(readBack, SUMMER_NIGHT + 7200);
    EXPECT_TRUE(mSnapshot->clockJumpLatched);
}

TEST_F(PumpServiceTimeTest, setClock_Should_ChangeNothing_When_TheTimeIsImpossibleOrTheClockFails)
{
    // Act
    dispatchAndFlush(SetClock{1000});
    mClock.setFailSet(true);
    dispatchAndFlush(SetClock{SUMMER_NIGHT + 7200});

    // Assert
    EXPECT_EQ(mClock.now(), SUMMER_NIGHT);
    EXPECT_FALSE(mSnapshot->clockJumpLatched);
}

TEST_F(PumpServiceTimeTest, phoneZone_Should_WaitForTheUser_WhileTheOldZoneKeepsRunning)
{
    // Act
    dispatchAndFlush(PhoneTimeZoneReport{PhoneTimeZone{540, 0}});

    // Assert
    ASSERT_TRUE(mSnapshot->waitingPhoneZone.has_value());
    EXPECT_EQ(mSnapshot->waitingPhoneZone->standardOffsetMinutes, 540);
    EXPECT_FLOAT_EQ(mSnapshot->scheduledBasalRateUph, 1.2f);
    EXPECT_EQ(mSnapshot->phoneZoneChanges, 0U);

    // Act
    dispatchAndFlush(RefusePhoneTimeZone{});

    // Assert
    EXPECT_FALSE(mSnapshot->waitingPhoneZone.has_value());
    EXPECT_EQ(mSnapshot->timeZone.source, TimeZoneSource::PLACE);
}

TEST_F(PumpServiceTimeTest, phoneZone_Should_BeUsedAndSaved_When_TheUserChoseAutomatic)
{
    // Act
    dispatchAndFlush(SetConfirmPhoneTimeZone{false});
    dispatchAndFlush(PhoneTimeZoneReport{PhoneTimeZone{540, 0}});

    // Assert
    EXPECT_EQ(mSnapshot->timeZone.source, TimeZoneSource::PHONE);
    EXPECT_EQ(mSnapshot->phoneZoneChanges, 1U);
    DeliveryLedger stored(mStorage);
    ASSERT_EQ(stored.init(), 0);
    EXPECT_EQ(stored.getTimeZoneSetting().offsets.standardOffsetMinutes, 540);
    EXPECT_FALSE(stored.getTimeZoneSetting().confirmPhoneZone);
}

TEST_F(PumpServiceTimeTest, phoneZone_Should_WaitUntilTheClockIsAccepted)
{
    // Arrange: January, while it really is July
    mDispatcher.dispatch(SetClock{SUMMER_NIGHT - 180 * 86400});
    mService.flushCommands();
    ASSERT_TRUE(mSnapshot->clockJumpLatched);

    // Act
    dispatchAndFlush(PhoneTimeZoneReport{PhoneTimeZone{60, 60}});
    EXPECT_EQ(mSnapshot->timeZone.source, TimeZoneSource::PLACE);
    dispatchAndFlush(SetClock{SUMMER_NIGHT});
    dispatchAndFlush(ClockJumpAcknowledge{});
    mService.tickBasal();

    // Assert: with the right date the phone and the pump agree
    EXPECT_EQ(mSnapshot->timeZone.source, TimeZoneSource::PLACE);
    EXPECT_EQ(mSnapshot->phoneZoneChanges, 0U);
}

TEST_F(PumpServiceTimeTest, timeZone_Should_StayTheSame_When_SavingFails)
{
    // Act
    mStorage.setFailAllWrites(true);
    dispatchAndFlush(SetTimeZone{placeSetting("Asia/Tokyo")});
    dispatchAndFlush(PhoneTimeZoneReport{PhoneTimeZone{60, 0}});
    mStorage.setFailAllWrites(false);

    // Assert
    EXPECT_EQ(mSnapshot->timeZone.placeIndex, placeSetting("Europe/Amsterdam").placeIndex);
    ASSERT_EQ(mRejections.size(), 2U);
    EXPECT_EQ(mRejections[0].reason, SafetyRejectReason::STORAGE_ERROR);
    EXPECT_EQ(mRejections[1].reason, SafetyRejectReason::STORAGE_ERROR);
}

TEST_F(PumpServiceTimeTest, invalidZones_Should_BeIgnored)
{
    // Act
    dispatchAndFlush(SetTimeZone{});
    dispatchAndFlush(PhoneTimeZoneReport{PhoneTimeZone{7, 0}});

    // Assert
    EXPECT_EQ(mSnapshot->timeZone.source, TimeZoneSource::PLACE);
    EXPECT_FALSE(mSnapshot->waitingPhoneZone.has_value());
}

TEST_F(PumpServiceTimeTest, newTimeZone_Should_NotChangeTheRateOfTimeThatPassed)
{
    // Arrange: 01:00 in London is 02:00 in Amsterdam. From 02:00 the rate is much higher.
    constexpr time_t LONDON_0100 = SUMMER_NIGHT;
    BasalProfile profile{};
    profile.segmentCount = 2U;
    profile.segments[0] = BasalSegment{0U, 0.0f};
    profile.segments[1] = BasalSegment{120U, 4.8f};
    makePumpReady();
    dispatchAndFlush(BasalProfileUpdate{profile});
    ASSERT_EQ(mClock.now(), LONDON_0100);

    // Act: one second at 4.8 U/h is less than a step
    dispatchAndFlush(SetTimeZone{placeSetting("Europe/London")});
    ASSERT_FLOAT_EQ(mSnapshot->effectiveBasalRateUph, 0.0f);
    mService.tickBasal();
    mClock.advance(59);
    dispatchAndFlush(SetTimeZone{placeSetting("Europe/Amsterdam")});
    ASSERT_FLOAT_EQ(mSnapshot->effectiveBasalRateUph, 4.8f);
    EXPECT_CALL(mMockDevice, onBolusRequest(_, _, _)).Times(0);
    mClock.advance(1);
    mService.tickBasal();
    ::testing::Mock::VerifyAndClearExpectations(&mMockDevice);

    // Act: the other way around, the minute at 4.8 U/h still counts
    allowAudioCalls(mMockDevice);
    mClock.advance(59);
    dispatchAndFlush(SetTimeZone{placeSetting("Europe/London")});
    EXPECT_CALL(mMockDevice, onBolusRequest(::testing::FloatEq(0.05f), _, _)).Times(1);
    mClock.advance(1);
    mService.tickBasal();
}

TEST_F(PumpServiceTimeTest, phoneSetting_Should_NotDelayTheBasalDose)
{
    // Arrange: one step per minute
    BasalProfile profile{};
    profile.segmentCount = 1U;
    profile.segments[0] = BasalSegment{0U, 3.0f};
    makePumpReady();
    dispatchAndFlush(BasalProfileUpdate{profile});
    mService.tickBasal();
    mClock.advance(60);

    // Act and assert
    dispatchAndFlush(SetConfirmPhoneTimeZone{false});
    EXPECT_CALL(mMockDevice, onBolusRequest(::testing::FloatEq(0.05f), _, _)).Times(1);
    mService.tickBasal();
    mService.tickBasal();
}

TEST_F(PumpServiceTimeTest, todaysInsulin_Should_Survive_When_AWrongDateIsCorrected)
{
    // Arrange
    makePumpReady();
    EXPECT_CALL(mMockDevice, onBolusRequest(2.0f, _, _)).Times(1);
    dispatchAndFlush(BolusRequest{2.0f, mClock.now()});
    BolusProgressUpdate done{};
    done.requestedAmount = 2.0f;
    done.deliveredAmount = 2.0f;
    done.deliveredTimestamp = mClock.now();
    done.completed = true;
    mService.emitBolusProgress(done);

    // Act: a day ahead, also while the zone is saved, and back
    dispatchAndFlush(SetClock{SUMMER_NIGHT + 86400});
    ASSERT_TRUE(mSnapshot->clockJumpLatched);
    mService.tickBasal();
    dispatchAndFlush(SetConfirmPhoneTimeZone{false});
    dispatchAndFlush(SetClock{SUMMER_NIGHT});
    dispatchAndFlush(ClockJumpAcknowledge{});

    // Assert
    EXPECT_FLOAT_EQ(mSnapshot->today.bolusUnits, 2.0f);
    EXPECT_FLOAT_EQ(mSnapshot->delivered.bolusUnits, 2.0f);

    // Act: this time it really is the next day
    dispatchAndFlush(SetClock{SUMMER_NIGHT + 86400});
    EXPECT_FLOAT_EQ(mSnapshot->today.bolusUnits, 2.0f);
    dispatchAndFlush(ClockJumpAcknowledge{});

    // Assert
    EXPECT_FLOAT_EQ(mSnapshot->today.bolusUnits, 0.0f);
    EXPECT_FLOAT_EQ(mSnapshot->delivered.bolusUnits, 2.0f);
}

TEST(PumpServiceNoTimeZoneTest, delivery_Should_StartOnlyAfterATimeZoneIsChosen)
{
    // Arrange
    EventDispatcher dispatcher;
    StrictMock<MockPumpDevice> device;
    InMemoryStorage storage;
    FakeClock clock{SUMMER_NIGHT};
    TestablePumpService service(dispatcher, device, storage, clock);
    std::optional<PumpTherapySnapshot> snapshot;
    std::vector<SafetyRejectionEvent> rejections;
    std::vector<PumpAnnunciationStatus> annunciations;
    dispatcher.subscribe<PumpTherapySnapshot>([&](const PumpTherapySnapshot &state) { snapshot = state; });
    dispatcher.subscribe<SafetyRejectionEvent>([&](const SafetyRejectionEvent &event) { rejections.push_back(event); });
    dispatcher.subscribe<PumpAnnunciationStatus>(
        [&](const PumpAnnunciationStatus &status) { annunciations.push_back(status); });
    allowAudioCalls(device);
    EXPECT_CALL(device, init()).Times(1);
    service.init();
    PumpStatus ready{};
    ready.reservoirAttached = true;
    ready.reservoirLevel = SFloat(100.0f);
    ready.primed = true;
    ready.calibrated = true;
    service.emitStatus(ready);
    service.getSafetySupervisor().setPrimed(true);

    // Act
    dispatcher.dispatch(BolusRequest{1.0f, clock.now()});
    service.flushCommands();

    // Assert
    ASSERT_EQ(rejections.size(), 1U);
    EXPECT_EQ(rejections[0].reason, SafetyRejectReason::TIME_ZONE_NOT_SET);
    ASSERT_FALSE(annunciations.empty());
    EXPECT_EQ(annunciations.back().annunciation, AnnunciationType::DATE_TIME_ISSUE);

    // Act
    dispatcher.dispatch(SetTimeZone{placeSetting("Europe/Amsterdam")});
    service.flushCommands();

    // Assert
    EXPECT_TRUE(annunciations.back().cancel);
    ASSERT_TRUE(snapshot.has_value());
    EXPECT_TRUE(snapshot->deliveryReady);
    EXPECT_CALL(device, onBolusRequest(1.0f, _, _)).Times(1);
    dispatcher.dispatch(BolusRequest{1.0f, clock.now()});
    service.flushCommands();
}

TEST(PumpServiceRecoveryTest, hourlyCap_Should_CountInsulin_When_TheClockIsCorrectedDuringTheStorageLockout)
{
    // Arrange: 6 U 58 minutes ago, then one failed read at boot
    InMemoryStorage storage;
    storeUtcTimeZone(storage);
    {
        DeliveryLedger ledger(storage);
        ASSERT_EQ(ledger.init(), 0);
        ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 6.0f, 100.0f, SUMMER_NIGHT - 58 * 60), 0);
        ASSERT_EQ(ledger.commitDelivery(6.0f, 94.0f, false, SUMMER_NIGHT - 58 * 60), 0);
    }
    storage.setFailReadKey(StorageKey::HISTORY);
    EventDispatcher dispatcher;
    StrictMock<MockPumpDevice> device;
    FakeClock clock{SUMMER_NIGHT};
    TestablePumpService service(dispatcher, device, storage, clock);
    std::vector<SafetyRejectionEvent> rejections;
    dispatcher.subscribe<SafetyRejectionEvent>([&](const SafetyRejectionEvent &event) { rejections.push_back(event); });
    allowAudioCalls(device);
    EXPECT_CALL(device, init()).Times(1);
    service.init();
    storage.clearFailReadKey();
    service.tickBasal();

    // Act: 5 minutes forward is no jump, so nobody has to acknowledge it
    dispatcher.dispatch(SetClock{SUMMER_NIGHT + 300});
    service.flushCommands();
    dispatcher.dispatch(StorageFaultReset{});
    service.flushCommands();
    PumpStatus ready{};
    ready.reservoirAttached = true;
    ready.reservoirLevel = SFloat(94.0f);
    ready.primed = true;
    ready.calibrated = true;
    service.emitStatus(ready);
    service.getSafetySupervisor().setPrimed(true);
    rejections.clear();
    dispatcher.dispatch(BolusRequest{15.0f, clock.now()});
    service.flushCommands();

    // Assert
    ASSERT_EQ(rejections.size(), 1U);
    EXPECT_EQ(rejections[0].reason, SafetyRejectReason::EXCEEDS_MAX_HOURLY_DELIVERY);
}

namespace
{
    constexpr RequestId PHONE_REQUEST{RequestSource::PHONE, 42U};

    class TherapyRequestTest : public PumpServiceTest
    {
    protected:
        void SetUp() override
        {
            PumpServiceTest::SetUp();
            mDispatcher.subscribe<RequestAnswer>([this](const RequestAnswer &answer) { mAnswers.push_back(answer); });
            mDispatcher.subscribe<PumpTherapySnapshot>([this](const PumpTherapySnapshot &snap) { mSnapshot = snap; });
            BasalProfile profile{};
            profile.segmentCount = 1U;
            profile.segments[0] = BasalSegment{0U, 3.0f}; // One 0.05 U dose a minute
            dispatchAndFlush(BasalProfileUpdate{profile});
            makePumpReady();
            mAnnunciations.clear();
            mAnswers.clear();
        }

        void expectAnswer(RequestKind kind, SafetyRejectReason reason)
        {
            ASSERT_EQ(mAnswers.size(), 1U);
            EXPECT_EQ(mAnswers[0].request.source, RequestSource::PHONE);
            EXPECT_EQ(mAnswers[0].request.number, 42U);
            EXPECT_EQ(mAnswers[0].kind, kind);
            EXPECT_EQ(mAnswers[0].accepted, reason == SafetyRejectReason::NONE);
            EXPECT_EQ(mAnswers[0].reason, reason);
            mAnswers.clear();
        }

        /// Start a bolus and return its ID.
        uint16_t startBolus(float units)
        {
            EXPECT_CALL(mMockDevice, onBolusRequest(units, _, _)).WillOnce(::testing::SaveArg<2>(&mDeliveryId));
            dispatchAndFlush(BolusRequest{units, mClock.now(), PHONE_REQUEST});
            const uint16_t id = mAnswers.empty() ? 0U : mAnswers.back().bolusId;
            mAnswers.clear();
            return id;
        }

        void finishDelivery(float requested, float delivered)
        {
            BolusProgressUpdate done{};
            done.requestedAmount = requested;
            done.deliveredAmount = delivered;
            done.deliveredTimestamp = mClock.now();
            done.completed = true;
            mService.emitBolusProgress(done);
        }

        void tickMinutes(int minutes)
        {
            for (int i = 0; i < minutes; ++i)
            {
                mClock.advance(60);
                mService.tickBasal();
            }
        }

        /// Keep a copy of the storage after every write from now on.
        void recordWrites()
        {
            mStorage.setOnWrite([this](uint32_t key) {
                mWrittenKeys.push_back(key);
                mPowerCuts.push_back(mStorage);
            });
        }

        /// Therapy must stay stopped if the power is cut after any of the recorded writes.
        void expectStoppedAfterEveryPowerCut()
        {
            mStorage.setOnWrite(nullptr);
            ASSERT_GT(mWrittenKeys.size(), 1U);
            EXPECT_EQ(mWrittenKeys[0], StorageKey::THERAPY_STOPPED);
            for (InMemoryStorage &storage : mPowerCuts)
            {
                storage.setOnWrite(nullptr);
                DeliveryLedger restarted(storage);
                (void)restarted.init();
                EXPECT_TRUE(restarted.isTherapyStopped());
            }
        }

        int countStopLogs()
        {
            const DeliveryLedger &ledger = mService.getDeliveryLedger();
            int count = 0;
            for (size_t i = 0U; i < ledger.getLogCount(); ++i)
            {
                LedgerLogEntry entry{};
                EXPECT_TRUE(ledger.getLogEntry(i, entry));
                count +=
                    (entry.type == LedgerEventType::THERAPY_STATE_CHANGED && entry.code == TherapyStateCode::STOPPED)
                        ? 1
                        : 0;
            }
            return count;
        }

        std::vector<RequestAnswer> mAnswers;
        std::vector<uint32_t> mWrittenKeys;
        std::vector<InMemoryStorage> mPowerCuts;
        PumpTherapySnapshot mSnapshot{};
        uint32_t mDeliveryId{0U};
    };
} // namespace

TEST_F(TherapyRequestTest, bolus_Should_BeAnsweredWithItsId_When_Accepted)
{
    // Arrange
    std::vector<BolusProgressUpdate> progress;
    mDispatcher.subscribe<BolusProgressUpdate>([&](const BolusProgressUpdate &update) { progress.push_back(update); });

    // Act
    const uint16_t id = startBolus(2.0f);
    const uint16_t activeId = mSnapshot.activeBolusId;
    finishDelivery(2.0f, 2.0f);

    // Assert
    EXPECT_NE(id, 0U);
    EXPECT_EQ(id, DeliveryLedger::bolusId(mDeliveryId));
    EXPECT_EQ(activeId, id);
    EXPECT_EQ(mSnapshot.activeBolusId, 0U);
    ASSERT_EQ(progress.size(), 1U);
    EXPECT_EQ(progress[0].bolusId, id);
}

TEST_F(TherapyRequestTest, request_Should_BeAnsweredWithTheReason_When_Refused)
{
    // Act and assert
    dispatchAndFlush(BolusRequest{50.0f, mClock.now(), PHONE_REQUEST});
    expectAnswer(RequestKind::BOLUS, SafetyRejectReason::EXCEEDS_MAX_SINGLE_BOLUS);
    dispatchAndFlush(TempBasalRequest{20.0f, 30U, mClock.now(), PHONE_REQUEST});
    expectAnswer(RequestKind::TEMP_BASAL, SafetyRejectReason::EXCEEDS_MAX_BASAL_RATE);
    dispatchAndFlush(TempBasalRequest{1.0f, 30U, mClock.now(), PHONE_REQUEST});
    expectAnswer(RequestKind::TEMP_BASAL, SafetyRejectReason::NONE);
    dispatchAndFlush(CancelTempBasal{PHONE_REQUEST});
    expectAnswer(RequestKind::CANCEL_TEMP_BASAL, SafetyRejectReason::NONE);
}

TEST_F(TherapyRequestTest, everyRequest_Should_BeAnswered_When_TheQueueIsFull)
{
    // Arrange: keep the pump from handling anything
    k_sched_lock();
    for (size_t i = 0U; i < TestablePumpService::COMMAND_QUEUE_DEPTH; ++i)
    {
        mDispatcher.dispatch(ClockJumpAcknowledge{});
    }

    // Act
    mDispatcher.dispatch(BolusRequest{1.0f, mClock.now(), PHONE_REQUEST});
    mDispatcher.dispatch(TempBasalRequest{1.0f, 30U, mClock.now(), PHONE_REQUEST});
    mDispatcher.dispatch(CancelTempBasal{PHONE_REQUEST});
    mDispatcher.dispatch(ResumeTherapy{PHONE_REQUEST});
    mDispatcher.dispatch(BasalProfileUpdate{BasalProfile{}, PHONE_REQUEST});
    const std::vector<RequestAnswer> answers = mAnswers;
    mDispatcher.dispatch(StopTherapy{PHONE_REQUEST});
    k_sched_unlock();
    mService.flushCommands();

    // Assert: everything is refused, except stop
    ASSERT_EQ(answers.size(), 5U);
    for (const RequestAnswer &answer : answers)
    {
        EXPECT_FALSE(answer.accepted);
        EXPECT_EQ(answer.reason, SafetyRejectReason::PUMP_BUSY);
        EXPECT_EQ(answer.request.number, 42U);
    }
    EXPECT_TRUE(mSnapshot.therapyStopped);
}

TEST_F(TherapyRequestTest, cancel_Should_OnlyStopTheBolusWithThatId)
{
    // Arrange
    const uint16_t first = startBolus(1.0f);
    finishDelivery(1.0f, 1.0f);
    const uint16_t second = startBolus(2.0f);
    ASSERT_NE(first, second);

    // Act and assert: an old ID, no ID and the right one. The strict mock refuses any other stop.
    dispatchAndFlush(CancelBolus{first, PHONE_REQUEST});
    expectAnswer(RequestKind::CANCEL_BOLUS, SafetyRejectReason::UNKNOWN_BOLUS_ID);
    dispatchAndFlush(CancelBolus{0U, PHONE_REQUEST});
    expectAnswer(RequestKind::CANCEL_BOLUS, SafetyRejectReason::UNKNOWN_BOLUS_ID);
    EXPECT_CALL(mMockDevice, onCancelDelivery(mDeliveryId)).Times(1);
    dispatchAndFlush(CancelBolus{second, PHONE_REQUEST});
    expectAnswer(RequestKind::CANCEL_BOLUS, SafetyRejectReason::NONE);
    finishDelivery(2.0f, 0.5f);
    EXPECT_FLOAT_EQ(mService.getDeliveryLedger().getDeliveredTotals().bolusUnits, 1.5f);

    // A late cancel must not touch the next basal dose
    EXPECT_CALL(mMockDevice, onBolusRequest(::testing::FloatNear(0.05f, 1e-4f), _, _)).Times(1);
    tickMinutes(2);
    dispatchAndFlush(CancelBolus{second, PHONE_REQUEST});
    expectAnswer(RequestKind::CANCEL_BOLUS, SafetyRejectReason::UNKNOWN_BOLUS_ID);
}

TEST_F(TherapyRequestTest, bolus_Should_NeverReachTheDevice_When_CanceledFirst)
{
    // Arrange: the sender cancels, or stops everything, as soon as it gets the answer
    bool stopAll = false;
    mDispatcher.subscribe<RequestAnswer>([&](const RequestAnswer &answer) {
        if (answer.kind == RequestKind::BOLUS && stopAll)
        {
            mDispatcher.dispatch(StopTherapy{PHONE_REQUEST});
        }
        else if (answer.kind == RequestKind::BOLUS)
        {
            mDispatcher.dispatch(CancelBolus{answer.bolusId, PHONE_REQUEST});
        }
    });
    std::vector<BolusProgressUpdate> progress;
    mDispatcher.subscribe<BolusProgressUpdate>([&](const BolusProgressUpdate &update) { progress.push_back(update); });
    EXPECT_CALL(mMockDevice, onCancelDelivery(_)).Times(1);
    EXPECT_CALL(mMockDevice, onStopBolusRequest()).Times(1);
    EXPECT_CALL(mMockDevice, onBolusRequest(_, _, _)).Times(0);

    for (const bool stop : {false, true})
    {
        // Act
        stopAll = stop;
        progress.clear();
        dispatchAndFlush(BolusRequest{2.0f, mClock.now(), PHONE_REQUEST});

        // Assert: closed once, with nothing delivered
        ASSERT_EQ(progress.size(), 1U);
        EXPECT_TRUE(progress[0].completed);
        EXPECT_NE(progress[0].bolusId, 0U);
        EXPECT_FLOAT_EQ(progress[0].deliveredAmount, 0.0f);
        EXPECT_EQ(mSnapshot.activeBolusId, 0U);
        EXPECT_EQ(mSnapshot.activeMode, PumpActiveMode::IDLE);
        EXPECT_FALSE(mService.getDeliveryLedger().hasPendingReconciliation());
        EXPECT_FLOAT_EQ(mService.getDeliveryLedger().getDeliveredTotals().bolusUnits, 0.0f);
    }
}

TEST_F(TherapyRequestTest, stop_Should_EndBolusAndTempBasal_And_BlockAllInsulin)
{
    // Arrange
    dispatchAndFlush(TempBasalRequest{1.0f, 60U, mClock.now()});
    (void)startBolus(5.0f);

    // Act
    EXPECT_CALL(mMockDevice, onStopBolusRequest()).Times(1);
    dispatchAndFlush(StopTherapy{PHONE_REQUEST});
    expectAnswer(RequestKind::STOP_THERAPY, SafetyRejectReason::NONE);
    finishDelivery(5.0f, 1.0f);

    // Assert: the strict mock refuses any delivery
    EXPECT_TRUE(mSnapshot.therapyStopped);
    EXPECT_FALSE(mSnapshot.deliveryReady);
    EXPECT_FALSE(mSnapshot.activeTbr.active);
    EXPECT_FLOAT_EQ(mSnapshot.effectiveBasalRateUph, 0.0f);
    dispatchAndFlush(BolusRequest{1.0f, mClock.now(), PHONE_REQUEST});
    expectAnswer(RequestKind::BOLUS, SafetyRejectReason::THERAPY_STOPPED);
    dispatchAndFlush(TempBasalRequest{1.0f, 60U, mClock.now(), PHONE_REQUEST});
    expectAnswer(RequestKind::TEMP_BASAL, SafetyRejectReason::THERAPY_STOPPED);
    mRejections.clear();
    tickMinutes(10);
    EXPECT_TRUE(mRejections.empty()); // Not an alarm every minute
}

TEST_F(TherapyRequestTest, primeAndRetract_Should_Work_When_TherapyIsStopped)
{
    // Arrange
    dispatchAndFlush(StopTherapy{});

    // Act and assert
    EXPECT_CALL(mMockDevice, onRetractRequest()).Times(1);
    dispatchAndFlush(RetractRequest{});
    PumpStatus retracted{};
    retracted.reservoirAttached = true;
    retracted.reservoirLevel = SFloat(200.0f);
    retracted.retractCompleted = true;
    retracted.operationalState = OperationalState::STANDBY;
    mService.emitStatus(retracted);
    EXPECT_CALL(mMockDevice, onPrimeRequest()).Times(1);
    dispatchAndFlush(PrimeRequest{});
    EXPECT_TRUE(mRejections.empty());
    EXPECT_TRUE(mSnapshot.therapyStopped);
}

TEST_F(TherapyRequestTest, resume_Should_NotDeliverMissedInsulin)
{
    // Arrange
    dispatchAndFlush(StopTherapy{});
    tickMinutes(12);
    mAnswers.clear();

    // Act
    dispatchAndFlush(ResumeTherapy{PHONE_REQUEST});
    expectAnswer(RequestKind::RESUME_THERAPY, SafetyRejectReason::NONE);

    // Assert: the first tick starts counting again, the second gives one minute
    EXPECT_FALSE(mSnapshot.therapyStopped);
    EXPECT_FLOAT_EQ(mSnapshot.effectiveBasalRateUph, 3.0f);
    EXPECT_CALL(mMockDevice, onBolusRequest(::testing::FloatNear(0.05f, 1e-4f), _, _)).Times(1);
    tickMinutes(2);
}

TEST_F(TherapyRequestTest, lastOneOfStopAndResume_Should_Win)
{
    // Act: resume waits in the queue when the user presses stop
    dispatchAndFlush(StopTherapy{});
    k_sched_lock();
    mDispatcher.dispatch(ResumeTherapy{PHONE_REQUEST});
    mDispatcher.dispatch(StopTherapy{});
    k_sched_unlock();
    mService.flushCommands();

    // Assert
    EXPECT_TRUE(mSnapshot.therapyStopped);
    ASSERT_EQ(mAnswers.size(), 3U);
    EXPECT_EQ(mAnswers.back().reason, SafetyRejectReason::CANCELED);

    // Act: and the other way around
    k_sched_lock();
    mDispatcher.dispatch(StopTherapy{});
    mDispatcher.dispatch(ResumeTherapy{});
    k_sched_unlock();
    mService.flushCommands();

    // Assert
    EXPECT_FALSE(mSnapshot.therapyStopped);
}

TEST_F(TherapyRequestTest, stop_Should_ActAtOnce_And_BeSavedLater_When_StorageFails)
{
    // Arrange
    mStorage.setFailAllWrites(true);

    // Act
    dispatchAndFlush(StopTherapy{});

    // Assert: stopped, with one alarm
    EXPECT_TRUE(mSnapshot.therapyStopped);
    EXPECT_FALSE(mService.getDeliveryLedger().isTherapyStopped());
    ASSERT_EQ(mAnnunciations.size(), 1U);
    EXPECT_EQ(mAnnunciations[0].annunciation, AnnunciationType::SYSTEM_ISSUE);

    // Act: resume cannot be saved either
    dispatchAndFlush(ResumeTherapy{PHONE_REQUEST});
    EXPECT_EQ(mAnswers.back().reason, SafetyRejectReason::STORAGE_ERROR);
    EXPECT_TRUE(mSnapshot.therapyStopped);
    mAnnunciations.clear();
    mStorage.setFailAllWrites(false);
    tickMinutes(1);

    // Assert: saved, and the alarm is over
    EXPECT_TRUE(mService.getDeliveryLedger().isTherapyStopped());
    ASSERT_EQ(mAnnunciations.size(), 1U);
    EXPECT_TRUE(mAnnunciations[0].cancel);
}

TEST_F(TherapyRequestTest, resume_Should_KeepAFaultLockout)
{
    // Arrange
    dispatchAndFlush(StopTherapy{});
    mService.getSafetySupervisor().latchFault(FaultLockoutFlags::OCCLUSION);

    // Act
    dispatchAndFlush(ResumeTherapy{});

    // Assert
    EXPECT_FALSE(mSnapshot.therapyStopped);
    EXPECT_TRUE(mSnapshot.faultLockout);
    EXPECT_FALSE(mSnapshot.deliveryReady);
}

TEST_F(TherapyRequestTest, reminder_Should_SoundEvery15Minutes_While_Stopped)
{
    // Arrange
    dispatchAndFlush(StopTherapy{});
    ::testing::Mock::VerifyAndClearExpectations(&mMockDevice);

    // Act and assert
    EXPECT_CALL(mMockDevice, checkMagneticField()).WillRepeatedly(::testing::Return(MagneticCheckResult::OK));
    EXPECT_CALL(mMockDevice, playAudioTone(_)).Times(0);
    tickMinutes(14);
    ::testing::Mock::VerifyAndClearExpectations(&mMockDevice);
    EXPECT_CALL(mMockDevice, checkMagneticField()).WillRepeatedly(::testing::Return(MagneticCheckResult::OK));
    EXPECT_CALL(mMockDevice, playAudioTone(AudioTone::WARNING_ALARM)).Times(2);
    tickMinutes(16);
    ::testing::Mock::VerifyAndClearExpectations(&mMockDevice);
    dispatchAndFlush(ResumeTherapy{});
    EXPECT_CALL(mMockDevice, checkMagneticField()).WillRepeatedly(::testing::Return(MagneticCheckResult::OK));
    EXPECT_CALL(mMockDevice, playAudioTone(_)).Times(0);
    EXPECT_CALL(mMockDevice, onBolusRequest(_, _, _)).Times(::testing::AnyNumber());
    tickMinutes(20);
}

TEST(TherapyStopRestartTest, therapy_Should_StayStopped_After_ARestart)
{
    for (const bool readable : {true, false})
    {
        // Arrange
        InMemoryStorage storage;
        storeUtcTimeZone(storage);
        {
            DeliveryLedger ledger(storage);
            ASSERT_EQ(ledger.init(), 0);
            ASSERT_FALSE(ledger.isTherapyStopped());
            ASSERT_EQ(ledger.saveTherapyStopped(readable), 0);
        }
        if (!readable)
        {
            storage.setFailReadKey(StorageKey::THERAPY_STOPPED); // Unknown counts as stopped
        }
        EventDispatcher dispatcher;
        StrictMock<MockPumpDevice> device;
        FakeClock clock{SUMMER_NIGHT};
        TestablePumpService service(dispatcher, device, storage, clock);
        PumpTherapySnapshot snapshot{};
        dispatcher.subscribe<PumpTherapySnapshot>([&](const PumpTherapySnapshot &snap) { snapshot = snap; });
        allowAudioCalls(device);
        EXPECT_CALL(device, init()).Times(1);

        // Act
        service.init();

        // Assert
        EXPECT_TRUE(snapshot.therapyStopped);
        dispatcher.dispatch(ResumeTherapy{});
        service.flushCommands();
        EXPECT_FALSE(snapshot.therapyStopped);
    }
}

TEST_F(TherapyRequestTest, stop_Should_BeSavedAgain_After_AStorageReset)
{
    // Arrange
    dispatchAndFlush(StopTherapy{});
    ASSERT_TRUE(mService.getDeliveryLedger().isTherapyStopped());
    mService.getSafetySupervisor().latchFault(FaultLockoutFlags::STORAGE);

    // Act
    dispatchAndFlush(StorageFaultReset{});
    tickMinutes(1);

    // Assert: a restart from this storage stays stopped
    EXPECT_TRUE(mSnapshot.therapyStopped);
    DeliveryLedger restarted(mStorage);
    ASSERT_EQ(restarted.init(), 0);
    EXPECT_TRUE(restarted.isTherapyStopped());
}

TEST_F(TherapyRequestTest, stop_Should_BeTheFirstWrite_When_TempBasalIsActive)
{
    // Arrange
    dispatchAndFlush(TempBasalRequest{1.0f, 60U, mClock.now()});
    recordWrites();

    // Act
    dispatchAndFlush(StopTherapy{});

    // Assert
    expectStoppedAfterEveryPowerCut();
}

TEST_F(TherapyRequestTest, stop_Should_BeTheFirstWrite_When_ItInterruptsABolus)
{
    // Arrange: the device reports the result before the stop is handled
    (void)startBolus(5.0f);
    EXPECT_CALL(mMockDevice, onStopBolusRequest()).WillOnce([this]() { finishDelivery(5.0f, 1.0f); });
    recordWrites();

    // Act
    dispatchAndFlush(StopTherapy{});

    // Assert: the bolus and the stop are both recorded
    expectStoppedAfterEveryPowerCut();
    EXPECT_FLOAT_EQ(mService.getDeliveryLedger().getDeliveredTotals().bolusUnits, 1.0f);
    EXPECT_EQ(countStopLogs(), 1);
}

TEST_F(TherapyRequestTest, stop_Should_BeTheFirstWrite_When_TheBolusHasNotStarted)
{
    // Arrange
    mDispatcher.subscribe<RequestAnswer>([this](const RequestAnswer &answer) {
        if (answer.kind == RequestKind::BOLUS)
        {
            recordWrites();
            mDispatcher.dispatch(StopTherapy{});
        }
    });
    EXPECT_CALL(mMockDevice, onStopBolusRequest()).Times(1);

    // Act
    dispatchAndFlush(BolusRequest{2.0f, mClock.now(), PHONE_REQUEST});
    mService.flushCommands(); // The stop came in while the bolus was handled

    // Assert
    expectStoppedAfterEveryPowerCut();
    EXPECT_EQ(countStopLogs(), 1);
}

TEST_F(TherapyRequestTest, unsavedStopAlarm_Should_StayUntilTheStopIsSaved)
{
    // Act
    mStorage.setFailAllWrites(true);
    dispatchAndFlush(StopTherapy{});
    ASSERT_TRUE(mSnapshot.annunciations.hasAnnunciation(AnnunciationType::SYSTEM_ISSUE));
    dispatchAndFlush(AlarmAcknowledge{AnnunciationType::SYSTEM_ISSUE});
    tickMinutes(3);

    // Assert: silent, but still there
    EXPECT_TRUE(mSnapshot.annunciations.isAnnunciationAcknowledged(AnnunciationType::SYSTEM_ISSUE));

    // Act and assert: gone once it is saved
    mStorage.setFailAllWrites(false);
    tickMinutes(1);
    EXPECT_FALSE(mSnapshot.annunciations.hasAnnunciation(AnnunciationType::SYSTEM_ISSUE));

    // Act and assert: or once the user resumes, before the next try to save
    dispatchAndFlush(ResumeTherapy{});
    mStorage.setFailAllWrites(true);
    dispatchAndFlush(StopTherapy{});
    ASSERT_TRUE(mSnapshot.annunciations.hasAnnunciation(AnnunciationType::SYSTEM_ISSUE));
    mStorage.setFailAllWrites(false);
    dispatchAndFlush(ResumeTherapy{});
    EXPECT_FALSE(mSnapshot.therapyStopped);
    EXPECT_FALSE(mSnapshot.annunciations.hasAnnunciation(AnnunciationType::SYSTEM_ISSUE));
}

TEST_F(TherapyRequestTest, alarmSnooze_Should_ReflectInSnapshotAndExpireOnAudioTick)
{
    // Arrange
    dispatchAndFlush(PumpAnnunciationStatus{AnnunciationType::BATTERY_LOW, false});
    ASSERT_TRUE(mSnapshot.annunciations.hasAnnunciation(AnnunciationType::BATTERY_LOW));
    EXPECT_FALSE(mSnapshot.annunciations.isAnnunciationSnoozed(AnnunciationType::BATTERY_LOW));

    // Act — snooze alarm
    dispatchAndFlush(AlarmSnooze{AnnunciationType::BATTERY_LOW});
    EXPECT_TRUE(mSnapshot.annunciations.isAnnunciationSnoozed(AnnunciationType::BATTERY_LOW));

    // Act — before snooze expiry, remains snoozed
    mClock.advance(annunciation_policy::SNOOZE_SEC - 1);
    mService.tickAudio();
    EXPECT_TRUE(mSnapshot.annunciations.isAnnunciationSnoozed(AnnunciationType::BATTERY_LOW));

    // Act — at snooze expiry, returns to pending in snapshot
    mClock.advance(1);
    mService.tickAudio();
    EXPECT_FALSE(mSnapshot.annunciations.isAnnunciationSnoozed(AnnunciationType::BATTERY_LOW));
    EXPECT_TRUE(mSnapshot.annunciations.hasAnnunciation(AnnunciationType::BATTERY_LOW));
}

TEST_F(TherapyRequestTest, failedSetClockOnValidClock_Should_KeepDateTimeIssueInSnapshot)
{
    // Arrange
    mClock.setFailSet(true);

    // Act — failed write raises DATE_TIME_ISSUE
    dispatchAndFlush(SetClock{mClock.now() + 10});

    // Assert — DATE_TIME_ISSUE is NOT auto-cleared just because the previous clock was valid
    ASSERT_TRUE(mSnapshot.annunciations.hasAnnunciation(AnnunciationType::DATE_TIME_ISSUE));
    EXPECT_GT(mSnapshot.snapshotSequence, 0U);

    // Act — successful retry clears the failed-write warning
    mClock.setFailSet(false);
    dispatchAndFlush(SetClock{mClock.now() + 10});
    EXPECT_FALSE(mSnapshot.annunciations.hasAnnunciation(AnnunciationType::DATE_TIME_ISSUE));

    // Act — a later real clock jump raises a fresh unacknowledged DATE_TIME_ISSUE
    dispatchAndFlush(SetClock{mClock.now() + 7200});
    EXPECT_TRUE(mSnapshot.clockJumpLatched);
    EXPECT_TRUE(mSnapshot.annunciations.hasAnnunciation(AnnunciationType::DATE_TIME_ISSUE));
    EXPECT_FALSE(mSnapshot.annunciations.isAnnunciationAcknowledged(AnnunciationType::DATE_TIME_ISSUE));
}

TEST_F(TherapyRequestTest, staleQueuedAcknowledge_Should_NotSilenceReRaisedAlarm)
{
    // Arrange — raise BATTERY_EMPTY, dispatch Ack (captures original sequence), then clear & re-raise before drain
    mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::BATTERY_EMPTY, false});
    const auto firstSeq = mSnapshot.annunciations.sequenceOf(AnnunciationType::BATTERY_EMPTY);
    ASSERT_TRUE(firstSeq.has_value());

    mDispatcher.dispatch(AlarmAcknowledge{AnnunciationType::BATTERY_EMPTY});
    mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::BATTERY_EMPTY, true});
    mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::BATTERY_EMPTY, false});
    const auto secondSeq = mSnapshot.annunciations.sequenceOf(AnnunciationType::BATTERY_EMPTY);
    ASSERT_TRUE(secondSeq.has_value());
    ASSERT_NE(*secondSeq, *firstSeq);

    // Act — drain queued Ack for the older instance
    mService.flushCommands();

    // Assert — replacement instance remains unacknowledged
    EXPECT_TRUE(mSnapshot.annunciations.hasAnnunciation(AnnunciationType::BATTERY_EMPTY));
    EXPECT_FALSE(mSnapshot.annunciations.isAnnunciationAcknowledged(AnnunciationType::BATTERY_EMPTY));
}

TEST_F(TherapyRequestTest, phoneSnoozeAfterLocalAck_Should_ReturnRefusedAnswer)
{
    // Arrange — raise BATTERY_EMPTY, then queue local Ack followed by phone Snooze before draining
    dispatchAndFlush(PumpAnnunciationStatus{AnnunciationType::BATTERY_EMPTY, false});
    ASSERT_TRUE(mSnapshot.annunciations.hasAnnunciation(AnnunciationType::BATTERY_EMPTY));

    k_sched_lock();
    mDispatcher.dispatch(AlarmAcknowledge{AnnunciationType::BATTERY_EMPTY});
    mDispatcher.dispatch(AlarmSnooze{AnnunciationType::BATTERY_EMPTY, RequestId{RequestSource::PHONE, 42U}});
    k_sched_unlock();

    // Act
    mService.flushCommands();

    // Assert — alarm stays acknowledged and unsnoozed, and phone receives a refused ALARM_SNOOZE answer
    EXPECT_TRUE(mSnapshot.annunciations.isAnnunciationAcknowledged(AnnunciationType::BATTERY_EMPTY));
    EXPECT_FALSE(mSnapshot.annunciations.isAnnunciationSnoozed(AnnunciationType::BATTERY_EMPTY));
    ASSERT_EQ(mAnswers.size(), 2U);
    EXPECT_EQ(mAnswers[1].request.number, 42U);
    EXPECT_EQ(mAnswers[1].kind, RequestKind::ALARM_SNOOZE);
    EXPECT_FALSE(mAnswers[1].accepted);
    EXPECT_EQ(mAnswers[1].reason, SafetyRejectReason::NO_ACTIVE_ANNUNCIATION);
}

TEST_F(TherapyRequestTest, safetyLimitsUpdate_Should_BeAllowedDuringBasalMicroBolus)
{
    // Arrange — start a basal micro-bolus without completing it yet (stays in DELIVERING_BASAL)
    mService.tickBasal(); // Anchor scheduler
    EXPECT_CALL(mMockDevice, onBolusRequest(_, _, _)).Times(1);
    mClock.advance(360); // 6 min at 0.8 U/h -> 0.08 U >= 0.05 U
    mService.tickBasal();
    ASSERT_EQ(mSnapshot.activeMode, PumpActiveMode::DELIVERING_BASAL);

    // Act — update safety limits while basal micro-bolus is active
    SafetyLimits updated = mSnapshot.safetyLimits;
    updated.lowReservoirWarningUnits = 25.0f;
    dispatchAndFlush(SafetyLimitsUpdate{updated});

    // Assert — accepted without PUMP_BUSY rejection
    EXPECT_FLOAT_EQ(mSnapshot.safetyLimits.lowReservoirWarningUnits, 25.0f);
}

TEST_F(TherapyRequestTest, stoppedBasalMicroBolus_Should_NotCreditCanceledPortionAsQuantization)
{
    // Arrange — 1.5 U/h = 0.025 U/min -> 0.05 U every 2 min
    BasalProfile profile{};
    profile.segmentCount = 1U;
    profile.segments[0] = BasalSegment{0U, 1.5f};
    dispatchAndFlush(BasalProfileUpdate{profile});
    mService.tickBasal(); // Anchor

    std::vector<float> requestedUnits;
    EXPECT_CALL(mMockDevice, onBolusRequest(_, _, _)).WillRepeatedly([&](float units, time_t, uint32_t) {
        requestedUnits.push_back(units);
    });

    // Act — trigger a 0.05 U basal pulse, then interrupt via StopBolus at 0.02 U delivered
    mClock.advance(120);
    mService.tickBasal();
    ASSERT_EQ(requestedUnits.size(), 1U);
    ASSERT_FLOAT_EQ(requestedUnits[0], 0.05f);

    EXPECT_CALL(mMockDevice, onStopBolusRequest()).Times(1);
    dispatchAndFlush(StopBolus{});
    static_cast<IPumpDeviceCallback &>(mService).bolusProgressUpdate(
        BolusProgressUpdate{0.05f, mClock.now(), 0.02f, mClock.now(), true});
    mService.flushCommands();

    // Act — advance 1 min (only 0.025 U accrued, < 0.05 U); must NOT fire another 0.05 U pulse
    mClock.advance(60);
    mService.tickBasal();

    // Assert
    EXPECT_EQ(requestedUnits.size(), 1U);
}

TEST_F(TherapyRequestTest, busyCarryoverPlusAccrual_Should_StayWithinMaxSingleBolusCap)
{
    // Arrange — 3.0 U/h (0.05 U/min) with 0.10 U maxSingleBolusUnits
    SafetyLimits limits = mSnapshot.safetyLimits;
    limits.maxSingleBolusUnits = 0.10f;
    dispatchAndFlush(SafetyLimitsUpdate{limits});

    BasalProfile profile{};
    profile.segmentCount = 1U;
    profile.segments[0] = BasalSegment{0U, 3.0f};
    dispatchAndFlush(BasalProfileUpdate{profile});
    mService.tickBasal(); // Anchor

    std::vector<float> basalRequests;
    EXPECT_CALL(mMockDevice, onBolusRequest(_, _, _)).WillRepeatedly([&](float units, time_t, uint32_t) {
        basalRequests.push_back(units);
    });

    // Hold pump busy with a 0.10 U user bolus across two 1-minute basal ticks (0.10 U carryover)
    dispatchAndFlush(BolusRequest{0.10f, mClock.now()});
    ASSERT_EQ(basalRequests.size(), 1U);
    mClock.advance(60);
    mService.tickBasal();
    mClock.advance(60);
    mService.tickBasal();

    // Complete the user bolus, then advance 1 more minute (+0.05 U fresh accrual -> 0.15 U total accumulated)
    static_cast<IPumpDeviceCallback &>(mService).bolusProgressUpdate(
        BolusProgressUpdate{0.10f, mClock.now(), 0.10f, mClock.now(), true});
    mService.flushCommands();
    basalRequests.clear();

    mClock.advance(60);
    mService.tickBasal();

    // Assert — bounded to 0.10 U (accepted, NOT rejected as EXCEEDS_MAX_SINGLE_BOLUS)
    ASSERT_EQ(basalRequests.size(), 1U);
    EXPECT_FLOAT_EQ(basalRequests[0], 0.10f);
}

TEST_F(TherapyRequestTest, faultLockoutBasalAccrual_Should_BeDiscardedAndNotDeliveredAfterRecovery)
{
    // Arrange — 5.0 U/h profile with 0.50 U single cap; anchor, then latch OCCLUSION_DETECTED
    SafetyLimits limits = mSnapshot.safetyLimits;
    limits.maxSingleBolusUnits = 0.50f;
    dispatchAndFlush(SafetyLimitsUpdate{limits});

    BasalProfile profile{};
    profile.segmentCount = 1U;
    profile.segments[0] = BasalSegment{0U, 5.0f};
    dispatchAndFlush(BasalProfileUpdate{profile});
    mService.tickBasal(); // Anchor

    EXPECT_CALL(mMockDevice, onStopBolusRequest()).Times(1);
    mDispatcher.dispatch(PumpFaultEvent{AnnunciationType::OCCLUSION_DETECTED});
    mService.flushCommands();
    ASSERT_TRUE(mSnapshot.faultLockout);

    // Advance 540 s (= 0.75 U accrued, > 0.50 U cap) while locked out and tick once
    mClock.advance(540);
    mService.tickBasal();

    // Clear occlusion and immediately set 0 U/h TBR for 30 min
    dispatchAndFlush(ClearOcclusionFault{});
    ASSERT_FALSE(mSnapshot.faultLockout);
    dispatchAndFlush(TempBasalRequest{0.0f, 30U, mClock.now()});

    // Act — advance 60 s and tick; must deliver ZERO insulin (no lockout catch-up)
    EXPECT_CALL(mMockDevice, onBolusRequest(_, _, _)).Times(0);
    mClock.advance(60);
    mService.tickBasal();
}

TEST_F(TherapyRequestTest, storageErrorBasalAccrual_Should_BeDiscardedAndNotDeliveredAfterRecovery)
{
    // Arrange — 5.0 U/h profile with 0.50 U single cap; anchor, then fail storage writes
    SafetyLimits limits = mSnapshot.safetyLimits;
    limits.maxSingleBolusUnits = 0.50f;
    dispatchAndFlush(SafetyLimitsUpdate{limits});

    BasalProfile profile{};
    profile.segmentCount = 1U;
    profile.segments[0] = BasalSegment{0U, 5.0f};
    dispatchAndFlush(BasalProfileUpdate{profile});
    mService.tickBasal(); // Anchor

    // Advance 540 s (= 0.75 U accrued, > 0.50 U cap) while writes fail so beginDeliveryLocked() fails
    mStorage.setFailAllWrites(true);
    EXPECT_CALL(mMockDevice, onBolusRequest(_, _, _)).Times(0);
    mClock.advance(540);
    mService.tickBasal();
    ASSERT_FALSE(mRejections.empty());
    ASSERT_EQ(mRejections.back().reason, SafetyRejectReason::STORAGE_ERROR);

    // Restore writes and immediately set 0 U/h TBR for 30 min
    mStorage.setFailAllWrites(false);
    dispatchAndFlush(TempBasalRequest{0.0f, 30U, mClock.now()});

    // Act — advance 60 s and tick; must deliver ZERO insulin (no post-storage-error catch-up)
    EXPECT_CALL(mMockDevice, onBolusRequest(_, _, _)).Times(0);
    mClock.advance(60);
    mService.tickBasal();
}

TEST_F(TherapyRequestTest, warningAcknowledgeOverlap_Should_NotCancelNewCriticalAlarmTicker)
{
    // Arrange — raise BATTERY_LOW, then inject BATTERY_EMPTY during stopAudioTone()
    dispatchAndFlush(PumpAnnunciationStatus{AnnunciationType::BATTERY_LOW, false});
    int criticalPlays = 0;
    EXPECT_CALL(mMockDevice, playAudioTone(AudioTone::CRITICAL_ALARM)).WillRepeatedly([&](AudioTone) {
        ++criticalPlays;
    });
    EXPECT_CALL(mMockDevice, stopAudioTone()).WillOnce([&]() {
        mDispatcher.dispatch(PumpAnnunciationStatus{AnnunciationType::BATTERY_EMPTY, false});
    });

    // Act — acknowledge BATTERY_LOW (triggers stopAudioTone -> raises BATTERY_EMPTY)
    dispatchAndFlush(AlarmAcknowledge{AnnunciationType::BATTERY_LOW});
    ASSERT_EQ(criticalPlays, 1);

    // Advance 6 s and allow the 1 Hz audio ticker to fire
    mClock.advance(6);
    k_msleep(1500);

    // Assert — CRITICAL_ALARM repeated (ticker was NOT canceled by stale keepTicker=false)
    EXPECT_GE(criticalPlays, 2);
}

TEST(TherapyStopRestartTest, stop_Should_BeSaved_When_TheOldStateCouldNotBeRead)
{
    // Arrange: running is saved, but cannot be read at the start
    InMemoryStorage storage;
    storeUtcTimeZone(storage);
    {
        DeliveryLedger ledger(storage);
        ASSERT_EQ(ledger.init(), 0);
        ASSERT_EQ(ledger.saveTherapyStopped(false), 0);
    }
    storage.setFailReadKey(StorageKey::THERAPY_STOPPED);
    EventDispatcher dispatcher;
    StrictMock<MockPumpDevice> device;
    FakeClock clock{SUMMER_NIGHT};
    TestablePumpService service(dispatcher, device, storage, clock);
    allowAudioCalls(device);
    EXPECT_CALL(device, init()).Times(1);
    service.init();
    storage.clearFailReadKey();

    // Act
    dispatcher.dispatch(StopTherapy{});
    service.flushCommands();

    // Assert
    DeliveryLedger restarted(storage);
    ASSERT_EQ(restarted.init(), 0);
    EXPECT_TRUE(restarted.isTherapyStopped());
}

TEST(VirtualPumpDeviceTest, stop_Should_ReportNothing_When_NothingIsRunning)
{
    // Arrange
    class Callback : public IPumpDeviceCallback
    {
    public:
        void pumpStatusUpdate(const PumpStatus &) override {}
        void bolusProgressUpdate(const BolusProgressUpdate &update) override
        {
            completed += update.completed ? 1 : 0;
        }
        int completed{0};
    } callback;
    VirtualPumpDevice::TimingConfig fastTiming{};
    fastTiming.primeStepMs = 5U;
    fastTiming.primeSteps = 2U;
    VirtualPumpDevice device(callback, fastTiming);
    IPumpDevice &pump = device;
    pump.onPrimeRequest();
    k_msleep(40);
    pump.onBolusRequest(0.1f, 1000, 1U);
    k_msleep(100);
    ASSERT_EQ(callback.completed, 1);

    // Act
    pump.onStopBolusRequest();

    // Assert: the old dose is not reported again
    EXPECT_EQ(callback.completed, 1);
}

TEST(VirtualPumpDeviceTest, prime_Should_TakeMultipleStepsAndConsumeReservoirGradually)
{
    // Arrange
    struct Recorder : public IPumpDeviceCallback
    {
        utils::mutex mtx;
        std::vector<PumpStatus> statuses;
        void pumpStatusUpdate(const PumpStatus &status) override
        {
            utils::lock_guard lock(mtx);
            statuses.push_back(status);
        }
        void bolusProgressUpdate(const BolusProgressUpdate &) override {}
    } rec;
    VirtualPumpDevice::TimingConfig timing{};
    timing.primeStepMs = 15U;
    timing.primeSteps = 4U;
    VirtualPumpDevice device(rec, timing);

    // Act
    device.onPrimeRequest();
    k_msleep(20);
    std::vector<PumpStatus> midStatuses;
    {
        utils::lock_guard lock(rec.mtx);
        midStatuses = rec.statuses;
    }

    // Assert: still priming mid-way, not yet primed
    ASSERT_FALSE(midStatuses.empty());
    EXPECT_EQ(midStatuses.back().operationalState, OperationalState::PRIMING);
    EXPECT_FALSE(midStatuses.back().primed.value_or(true));

    // Act: wait for prime to finish
    k_msleep(100);
    std::vector<PumpStatus> finalStatuses;
    {
        utils::lock_guard lock(rec.mtx);
        finalStatuses = rec.statuses;
    }

    // Assert: primed, READY, and ~10 U consumed
    ASSERT_FALSE(finalStatuses.empty());
    EXPECT_EQ(finalStatuses.back().operationalState, OperationalState::READY);
    EXPECT_TRUE(finalStatuses.back().primed.value_or(false));
    ASSERT_TRUE(finalStatuses.back().reservoirLevel.has_value());
    EXPECT_NEAR(finalStatuses.back().reservoirLevel->toFloat(), 290.0f, 0.2f);
}

TEST(VirtualPumpDeviceTest, stopDuringPrime_Should_AbortUnprimed)
{
    // Arrange
    struct Recorder : public IPumpDeviceCallback
    {
        utils::mutex mtx;
        std::vector<PumpStatus> statuses;
        void pumpStatusUpdate(const PumpStatus &status) override
        {
            utils::lock_guard lock(mtx);
            statuses.push_back(status);
        }
        void bolusProgressUpdate(const BolusProgressUpdate &) override {}
    } rec;
    VirtualPumpDevice::TimingConfig timing{};
    timing.primeStepMs = 40U;
    timing.primeSteps = 10U;
    VirtualPumpDevice device(rec, timing);

    // Act
    device.onPrimeRequest();
    k_msleep(30);
    device.onStopBolusRequest();
    k_msleep(40);
    std::vector<PumpStatus> statuses;
    {
        utils::lock_guard lock(rec.mtx);
        statuses = rec.statuses;
    }

    // Assert
    ASSERT_FALSE(statuses.empty());
    EXPECT_EQ(statuses.back().operationalState, OperationalState::STANDBY);
    EXPECT_FALSE(statuses.back().primed.value_or(true));
}

TEST(VirtualPumpDeviceTest, retract_Should_TakeMultipleStepsAndRestoreReservoir)
{
    // Arrange
    struct Recorder : public IPumpDeviceCallback
    {
        utils::mutex mtx;
        std::vector<PumpStatus> statuses;
        void pumpStatusUpdate(const PumpStatus &status) override
        {
            utils::lock_guard lock(mtx);
            statuses.push_back(status);
        }
        void bolusProgressUpdate(const BolusProgressUpdate &) override {}
    } rec;
    VirtualPumpDevice::TimingConfig timing{};
    timing.primeStepMs = 5U;
    timing.primeSteps = 2U;
    timing.retractTickMs = 15U;
    timing.retractMinMs = 60U;
    timing.retractMaxMs = 120U;
    VirtualPumpDevice device(rec, timing);
    device.onPrimeRequest();
    k_msleep(40);
    {
        utils::lock_guard lock(rec.mtx);
        rec.statuses.clear();
    }

    // Act
    device.onRetractRequest();
    k_msleep(20);
    std::vector<PumpStatus> midStatuses;
    {
        utils::lock_guard lock(rec.mtx);
        midStatuses = rec.statuses;
    }

    // Assert: non-idle PREPARING while retracting
    ASSERT_FALSE(midStatuses.empty());
    EXPECT_EQ(midStatuses.back().operationalState, OperationalState::PREPARING);
    EXPECT_FALSE(midStatuses.back().retractCompleted.value_or(false));

    // Act: wait for completion
    k_msleep(120);
    std::vector<PumpStatus> finalStatuses;
    {
        utils::lock_guard lock(rec.mtx);
        finalStatuses = rec.statuses;
    }

    // Assert: STANDBY, retractCompleted == true, reservoir restored to 300 U
    ASSERT_FALSE(finalStatuses.empty());
    EXPECT_EQ(finalStatuses.back().operationalState, OperationalState::STANDBY);
    EXPECT_TRUE(finalStatuses.back().retractCompleted.value_or(false));
    ASSERT_TRUE(finalStatuses.back().reservoirLevel.has_value());
    EXPECT_NEAR(finalStatuses.back().reservoirLevel->toFloat(), 300.0f, 0.2f);
}

TEST(VirtualPumpDeviceTest, stopDuringRetract_Should_AbortWithoutCompletingRetract)
{
    // Arrange
    struct Recorder : public IPumpDeviceCallback
    {
        utils::mutex mtx;
        std::vector<PumpStatus> statuses;
        void pumpStatusUpdate(const PumpStatus &status) override
        {
            utils::lock_guard lock(mtx);
            statuses.push_back(status);
        }
        void bolusProgressUpdate(const BolusProgressUpdate &) override {}
    } rec;
    VirtualPumpDevice::TimingConfig timing{};
    timing.retractTickMs = 40U;
    timing.retractMinMs = 400U;
    timing.retractMaxMs = 800U;
    VirtualPumpDevice device(rec, timing);

    // Act
    device.onRetractRequest();
    k_msleep(30);
    device.onStopBolusRequest();
    k_msleep(40);
    std::vector<PumpStatus> statuses;
    {
        utils::lock_guard lock(rec.mtx);
        statuses = rec.statuses;
    }

    // Assert
    ASSERT_FALSE(statuses.empty());
    EXPECT_EQ(statuses.back().operationalState, OperationalState::STANDBY);
    EXPECT_FALSE(statuses.back().retractCompleted.value_or(true));
}

TEST(VirtualPumpDeviceTest, calibrate_Should_StepSmoothlyAndSupportAbort)
{
    // Arrange
    struct Recorder : public IPumpDeviceCallback
    {
        utils::mutex mtx;
        std::vector<CalibrationProgressUpdate> updates;
        void pumpStatusUpdate(const PumpStatus &) override {}
        void bolusProgressUpdate(const BolusProgressUpdate &) override {}
        void calibrationProgressUpdate(const CalibrationProgressUpdate &u) override
        {
            utils::lock_guard lock(mtx);
            updates.push_back(u);
        }
    } rec;
    VirtualPumpDevice::TimingConfig timing{};
    timing.calibrateTickMs = 10U;
    timing.calibrateStepPct = 20U;
    VirtualPumpDevice device(rec, timing);

    // Act: run full calibration
    device.onCalibrateRequest();
    k_msleep(120);
    std::vector<CalibrationProgressUpdate> updates;
    {
        utils::lock_guard lock(rec.mtx);
        updates = rec.updates;
    }

    // Assert: 0%, 20%, 40%, 60%, 80%, 100% PASSED
    ASSERT_GE(updates.size(), 6U);
    EXPECT_EQ(updates.front().percent, 0U);
    EXPECT_FALSE(updates.front().completed);
    EXPECT_EQ(updates[1].percent, 20U);
    EXPECT_TRUE(updates.back().completed);
    EXPECT_EQ(updates.back().percent, 100U);
    EXPECT_EQ(updates.back().outcome, CalibrationOutcome::PASSED);

    // Act: start calibration and abort mid-way
    {
        utils::lock_guard lock(rec.mtx);
        rec.updates.clear();
    }
    device.onCalibrateRequest();
    k_msleep(25);
    device.onStopBolusRequest();
    k_msleep(30);
    {
        utils::lock_guard lock(rec.mtx);
        updates = rec.updates;
    }

    // Assert
    ASSERT_FALSE(updates.empty());
    EXPECT_TRUE(updates.back().completed);
    EXPECT_EQ(updates.back().outcome, CalibrationOutcome::ABORTED);
}

TEST_F(TherapyRequestTest, bolus_Should_NotStart_When_ItWaitedTooLong)
{
    // Arrange
    mClock.setUptime(100);
    k_sched_lock();
    mDispatcher.dispatch(BolusRequest{1.0f, mClock.now(), PHONE_REQUEST});

    // Act: the strict mock refuses any delivery
    mClock.setUptime(111);
    k_sched_unlock();
    mService.flushCommands();

    // Assert
    expectAnswer(RequestKind::BOLUS, SafetyRejectReason::REQUEST_TOO_OLD);
    EXPECT_FALSE(mService.getDeliveryLedger().hasPendingReconciliation());
    EXPECT_FLOAT_EQ(mService.getDeliveryLedger().getDeliveredTotals().bolusUnits, 0.0f);
    EXPECT_EQ(mSnapshot.activeMode, PumpActiveMode::IDLE);
    ASSERT_EQ(mAnnunciations.size(), 1U);
    EXPECT_EQ(mAnnunciations[0].annunciation, AnnunciationType::BOLUS_CANCELED);
    EXPECT_NE(startBolus(1.0f), 0U);
}

TEST_F(TherapyRequestTest, bolus_Should_Start_When_ItWaitedForTheMaximumTime)
{
    // Arrange
    mClock.setUptime(100);
    EXPECT_CALL(mMockDevice, onBolusRequest(1.0f, _, _)).Times(1);
    k_sched_lock();
    mDispatcher.dispatch(BolusRequest{1.0f, mClock.now(), PHONE_REQUEST});

    // Act
    mClock.setUptime(110);
    k_sched_unlock();
    mService.flushCommands();

    // Assert
    expectAnswer(RequestKind::BOLUS, SafetyRejectReason::NONE);
}

TEST_F(TherapyRequestTest, bolus_Should_NotStart_When_SavingItTakesTooLong)
{
    // Arrange
    mClock.setUptime(100);
    mStorage.setOnWrite([this](uint32_t) { mClock.setUptime(120); });

    // Act
    dispatchAndFlush(BolusRequest{1.0f, mClock.now(), PHONE_REQUEST});
    mStorage.setOnWrite(nullptr);

    // Assert
    expectAnswer(RequestKind::BOLUS, SafetyRejectReason::REQUEST_TOO_OLD);
    EXPECT_FALSE(mService.getDeliveryLedger().hasPendingReconciliation());
    EXPECT_FLOAT_EQ(mService.getDeliveryLedger().getDeliveredTotals().bolusUnits, 0.0f);
}

TEST_F(TherapyRequestTest, runningBolus_Should_BeInTheSnapshot)
{
    // Act
    EXPECT_CALL(mMockDevice, onBolusRequest(1.5f, _, _)).Times(1);
    dispatchAndFlush(BolusRequest{1.5f, mClock.now(), PHONE_REQUEST, BolusActivationType::COMMANDED});

    // Assert
    EXPECT_NE(mSnapshot.activeBolusId, 0U);
    EXPECT_FLOAT_EQ(mSnapshot.activeBolus.units, 1.5f);
    EXPECT_EQ(mSnapshot.activeBolus.source, RequestSource::PHONE);
    EXPECT_EQ(mSnapshot.activeBolus.activationType, BolusActivationType::COMMANDED);
}

TEST_F(TherapyRequestTest, tempBasal_Should_FollowTheStartRule)
{
    // Arrange
    const auto request = [this](float rate, TempBasalStart start) {
        dispatchAndFlush(TempBasalRequest{rate, 30U, mClock.now(), PHONE_REQUEST, start});
    };

    // Act and assert: nothing to change yet
    request(1.0f, TempBasalStart::CHANGE_ONLY);
    expectAnswer(RequestKind::TEMP_BASAL, SafetyRejectReason::NO_ACTIVE_TBR);
    EXPECT_FALSE(mSnapshot.activeTbr.active);
    request(1.0f, TempBasalStart::NEW_ONLY);
    expectAnswer(RequestKind::TEMP_BASAL, SafetyRejectReason::NONE);

    // A second one only as a change
    request(2.0f, TempBasalStart::NEW_ONLY);
    expectAnswer(RequestKind::TEMP_BASAL, SafetyRejectReason::TBR_ACTIVE);
    EXPECT_FLOAT_EQ(mSnapshot.activeTbr.rateUph, 1.0f);
    request(2.0f, TempBasalStart::CHANGE_ONLY);
    expectAnswer(RequestKind::TEMP_BASAL, SafetyRejectReason::NONE);
    EXPECT_FLOAT_EQ(mSnapshot.activeTbr.rateUph, 2.0f);
    EXPECT_TRUE(mRejections.empty());

    // It has run out, but the basal tick has not seen that yet
    mClock.advance(30 * 60);
    request(1.5f, TempBasalStart::CHANGE_ONLY);
    expectAnswer(RequestKind::TEMP_BASAL, SafetyRejectReason::NO_ACTIVE_TBR);
    request(1.5f, TempBasalStart::NEW_ONLY);
    expectAnswer(RequestKind::TEMP_BASAL, SafetyRejectReason::NONE);
}

TEST_F(TherapyRequestTest, tempBasalFromThePhone_Should_EndWithoutANotice)
{
    // Arrange
    EXPECT_CALL(mMockDevice, onBolusRequest(_, _, _)).Times(::testing::AnyNumber());
    dispatchAndFlush(CancelTempBasal{PHONE_REQUEST});
    expectAnswer(RequestKind::CANCEL_TEMP_BASAL, SafetyRejectReason::NO_ACTIVE_TBR);

    // Act: cancelled by the phone, then one that runs out
    dispatchAndFlush(TempBasalRequest{0.0f, 30U, mClock.now(), PHONE_REQUEST});
    dispatchAndFlush(CancelTempBasal{PHONE_REQUEST});
    EXPECT_FALSE(mSnapshot.activeTbr.active);
    dispatchAndFlush(TempBasalRequest{0.0f, 2U, mClock.now(), PHONE_REQUEST});
    tickMinutes(3);

    // Assert
    EXPECT_FALSE(mSnapshot.activeTbr.active);
    EXPECT_TRUE(mAnnunciations.empty());

    // One set on the pump still gives a notice
    dispatchAndFlush(TempBasalRequest{0.0f, 2U, mClock.now()});
    tickMinutes(3);
    ASSERT_EQ(mAnnunciations.size(), 1U);
    EXPECT_EQ(mAnnunciations[0].annunciation, AnnunciationType::TBR_OVER);
}

TEST_F(TherapyRequestTest, tempBasalFromThePhone_Should_GiveANotice_When_AClockJumpEndsIt)
{
    // Arrange
    dispatchAndFlush(TempBasalRequest{0.0f, 60U, mClock.now(), PHONE_REQUEST});

    // Act
    mClock.jumpWallClock(2 * 3600);
    mService.tickBasal();

    // Assert
    ASSERT_FALSE(mAnnunciations.empty());
    EXPECT_EQ(mAnnunciations[0].annunciation, AnnunciationType::TBR_OVER);
}

TEST_F(TherapyRequestTest, basalProfile_Should_BeAnswered_And_CountedForThePhone)
{
    // Arrange
    BasalProfile profile{};
    profile.segmentCount = 1U;
    profile.segments[0] = BasalSegment{0U, 1.0f};
    BasalProfile tooHigh = profile;
    tooHigh.segments[0].rateUph = 20.0f;

    // Act and assert
    dispatchAndFlush(BasalProfileUpdate{tooHigh, PHONE_REQUEST});
    expectAnswer(RequestKind::BASAL_PROFILE, SafetyRejectReason::EXCEEDS_MAX_BASAL_RATE);
    EXPECT_FLOAT_EQ(mService.getDeliveryLedger().getBasalProfile().segments[0].rateUph, 3.0f);
    EXPECT_FLOAT_EQ(mSnapshot.totalDailyBasalUnits, 72.0f);
    EXPECT_EQ(mSnapshot.phoneProfileChanges, 0U);

    dispatchAndFlush(BasalProfileUpdate{profile, PHONE_REQUEST});
    expectAnswer(RequestKind::BASAL_PROFILE, SafetyRejectReason::NONE);
    EXPECT_FLOAT_EQ(mService.getDeliveryLedger().getBasalProfile().segments[0].rateUph, 1.0f);
    EXPECT_FLOAT_EQ(mSnapshot.totalDailyBasalUnits, 24.0f);
    EXPECT_EQ(mSnapshot.phoneProfileChanges, 1U);

    dispatchAndFlush(BasalProfileUpdate{profile});
    EXPECT_EQ(mSnapshot.phoneProfileChanges, 1U);
}

TEST_F(TherapyRequestTest, basalTemplateActivation_Should_ClampTargetAndSynchronizeSchedulerAndReboot)
{
    // Arrange
    BasalProfile active = mService.getDeliveryLedger().getBasalProfile();
    active.segments[0].rateUph = 1.0f;
    dispatchAndFlush(BasalProfileUpdate{active});
    BasalProfile inactive = active;
    inactive.segments[0].rateUph = 4.0f;
    dispatchAndFlush(BasalProfileUpdate{inactive, {}, 2U});
    SafetyLimits lower = mService.getSafetySupervisor().getLimits();
    lower.maxBasalRateUph = 2.0f;
    dispatchAndFlush(SafetyLimitsUpdate{lower});
    ASSERT_FLOAT_EQ(mService.getDeliveryLedger().getBasalTemplates().slot(2U).segments[0].rateUph, 4.0f);
    const uint32_t previousRevision = mSnapshot.basalTemplateRevision;
    mAnswers.clear();

    // Act
    dispatchAndFlush(BasalTemplateActivate{2U, PHONE_REQUEST});

    // Assert: the selected target is clamped once, and every runtime view selects the same profile.
    expectAnswer(RequestKind::BASAL_TEMPLATE_ACTIVATE, SafetyRejectReason::NONE);
    EXPECT_EQ(mSnapshot.activeBasalTemplate, 2U);
    EXPECT_EQ(mSnapshot.configuredBasalTemplates, 0x03U);
    EXPECT_GT(mSnapshot.basalTemplateRevision, previousRevision);
    EXPECT_FLOAT_EQ(mService.getDeliveryLedger().getBasalProfile().segments[0].rateUph, 2.0f);
    EXPECT_FLOAT_EQ(mSnapshot.totalDailyBasalUnits, 48.0f);
    EXPECT_FLOAT_EQ(mService.getBasalScheduler().getProfile().segments[0].rateUph, 2.0f);
    EXPECT_EQ(mSnapshot.phoneProfileChanges, 1U);

    EventDispatcher rebootDispatcher;
    StrictMock<MockPumpDevice> rebootDevice;
    allowAudioCalls(rebootDevice);
    EXPECT_CALL(rebootDevice, init()).Times(1);
    TestablePumpService rebooted(rebootDispatcher, rebootDevice, mStorage, mClock);
    rebooted.init();
    EXPECT_EQ(rebooted.getDeliveryLedger().getBasalTemplates().activeTemplate, 2U);
    EXPECT_FLOAT_EQ(rebooted.getBasalScheduler().getProfile().segments[0].rateUph, 2.0f);
}

TEST_F(TherapyRequestTest, basalTemplateActivationWriteFailure_Should_KeepPreviousSchedulerAndSnapshot)
{
    // Arrange
    BasalProfile inactive = mService.getDeliveryLedger().getBasalProfile();
    inactive.segments[0].rateUph = 4.0f;
    dispatchAndFlush(BasalProfileUpdate{inactive, {}, 2U});
    const uint32_t previousRevision = mSnapshot.basalTemplateRevision;
    mStorage.setFailNextWrite(true);
    mAnswers.clear();

    // Act
    dispatchAndFlush(BasalTemplateActivate{2U, PHONE_REQUEST});

    // Assert
    expectAnswer(RequestKind::BASAL_TEMPLATE_ACTIVATE, SafetyRejectReason::STORAGE_ERROR);
    EXPECT_EQ(mSnapshot.activeBasalTemplate, 1U);
    EXPECT_EQ(mSnapshot.basalTemplateRevision, previousRevision);
    EXPECT_FLOAT_EQ(mService.getDeliveryLedger().getBasalProfile().segments[0].rateUph, 3.0f);
    EXPECT_FLOAT_EQ(mSnapshot.totalDailyBasalUnits, 72.0f);
    EXPECT_FLOAT_EQ(mService.getBasalScheduler().getProfile().segments[0].rateUph, 3.0f);
    EXPECT_FLOAT_EQ(mService.getDeliveryLedger().getBasalTemplates().slot(2U).segments[0].rateUph, 4.0f);
}

TEST_F(TherapyRequestTest, basalTemplateRead_Should_ReturnOnlyRequestedProfile)
{
    // Arrange
    BasalProfile inactive = mService.getDeliveryLedger().getBasalProfile();
    inactive.segments[0].rateUph = 4.0f;
    dispatchAndFlush(BasalProfileUpdate{inactive, {}, 2U});
    std::vector<BasalTemplateView> views;
    mDispatcher.subscribe<BasalTemplateView>([&views](const BasalTemplateView &view) { views.push_back(view); });
    const uint32_t previousRevision = mSnapshot.basalTemplateRevision;

    // Act
    dispatchAndFlush(BasalTemplateRead{2U, PHONE_REQUEST});

    // Assert: one profile crosses the service boundary; the shared active snapshot does not change.
    ASSERT_EQ(views.size(), 1U);
    EXPECT_TRUE(views[0].accepted);
    EXPECT_EQ(views[0].request.number, PHONE_REQUEST.number);
    EXPECT_EQ(views[0].templateNumber, 2U);
    EXPECT_EQ(views[0].revision, previousRevision);
    EXPECT_FLOAT_EQ(views[0].profile.segments[0].rateUph, 4.0f);
    EXPECT_EQ(mSnapshot.activeBasalTemplate, 1U);
    EXPECT_EQ(mSnapshot.basalTemplateRevision, previousRevision);
    EXPECT_FLOAT_EQ(mService.getDeliveryLedger().getBasalProfile().segments[0].rateUph, 3.0f);

    // Act and assert: an unconfigured slot is refused without changing the active snapshot.
    dispatchAndFlush(BasalTemplateRead{3U, PHONE_REQUEST});
    ASSERT_EQ(views.size(), 2U);
    EXPECT_FALSE(views[1].accepted);
    EXPECT_EQ(views[1].reason, SafetyRejectReason::INVALID_INPUT);
}

TEST_F(TherapyRequestTest, basalTemplateEdit_Should_RejectStaleTemplateAndRevision)
{
    // Arrange: a screen draft belongs to template 1 and its opening revision.
    const uint8_t draftTemplate = mSnapshot.activeBasalTemplate;
    const uint32_t draftRevision = mSnapshot.basalTemplateRevision;
    BasalProfile profile = mService.getDeliveryLedger().getBasalProfile();
    profile.segments[0].rateUph = 0.5f;
    dispatchAndFlush(BasalProfileUpdate{profile, {}, 2U});
    dispatchAndFlush(BasalTemplateActivate{2U, {}});
    mAnswers.clear();
    profile.segments[0].rateUph = 2.5f;

    // Act: activation made the template-1 draft stale.
    dispatchAndFlush(
        BasalProfileUpdate{profile, RequestId{RequestSource::PUMP_SCREEN, 42U}, draftTemplate, draftRevision});

    // Assert: it cannot overwrite template 2, even if the sender omitted its target.
    ASSERT_EQ(mAnswers.size(), 1U);
    EXPECT_EQ(mAnswers[0].reason, SafetyRejectReason::STALE_REQUEST);
    mAnswers.clear();
    EXPECT_FLOAT_EQ(mService.getDeliveryLedger().getBasalProfile().segments[0].rateUph, 0.5f);
    EXPECT_FLOAT_EQ(mService.getBasalScheduler().getProfile().segments[0].rateUph, 0.5f);

    // Arrange: a same-template phone edit also makes the older screen revision stale.
    const uint32_t beforePhoneEdit = mSnapshot.basalTemplateRevision;
    profile.segments[0].rateUph = 1.0f;
    dispatchAndFlush(BasalProfileUpdate{profile, PHONE_REQUEST, 2U, beforePhoneEdit});
    expectAnswer(RequestKind::BASAL_PROFILE, SafetyRejectReason::NONE);
    profile.segments[0].rateUph = 2.5f;

    // Act and assert
    dispatchAndFlush(BasalProfileUpdate{profile, RequestId{RequestSource::PUMP_SCREEN, 42U}, 2U, beforePhoneEdit});
    ASSERT_EQ(mAnswers.size(), 1U);
    EXPECT_EQ(mAnswers[0].reason, SafetyRejectReason::STALE_REQUEST);
    mAnswers.clear();
    EXPECT_FLOAT_EQ(mService.getDeliveryLedger().getBasalProfile().segments[0].rateUph, 1.0f);

    // Act and assert: reopening at the current revision succeeds.
    dispatchAndFlush(
        BasalProfileUpdate{profile, RequestId{RequestSource::PUMP_SCREEN, 42U}, 2U, mSnapshot.basalTemplateRevision});
    ASSERT_EQ(mAnswers.size(), 1U);
    EXPECT_EQ(mAnswers[0].reason, SafetyRejectReason::NONE);
    EXPECT_FLOAT_EQ(mService.getBasalScheduler().getProfile().segments[0].rateUph, 2.5f);
}

TEST_F(TherapyRequestTest, basalTemplateEdit_Should_RejectStaleDraft_When_PhoneActivatesAfterClear)
{
    // Arrange: configure slot 2 at 0.5 U/h, stop therapy, clear active selection, then activate slot 2 from phone
    BasalProfile slot2 = mService.getDeliveryLedger().getBasalProfile();
    slot2.segments[0].rateUph = 0.5f;
    dispatchAndFlush(BasalProfileUpdate{slot2, {}, 2U});
    dispatchAndFlush(StopTherapy{});
    dispatchAndFlush(ClearActiveBasalTemplate{});
    ASSERT_EQ(mSnapshot.activeBasalTemplate, BasalProfileTemplates::NO_ACTIVE_TEMPLATE);
    const uint32_t preActivationRevision = mSnapshot.basalTemplateRevision;
    ASSERT_GT(preActivationRevision, 0U);
    dispatchAndFlush(BasalTemplateActivate{2U, PHONE_REQUEST});
    ASSERT_EQ(mSnapshot.activeBasalTemplate, 2U);
    mAnswers.clear();

    // Act: a stale screen save carrying the pre-activation revision must be rejected
    BasalProfile staleEdit = slot2;
    staleEdit.segments[0].rateUph = 2.5f;
    dispatchAndFlush(
        BasalProfileUpdate{staleEdit, RequestId{RequestSource::PUMP_SCREEN, 43U}, 2U, preActivationRevision});

    // Assert
    ASSERT_EQ(mAnswers.size(), 1U);
    EXPECT_EQ(mAnswers[0].request.source, RequestSource::PUMP_SCREEN);
    EXPECT_EQ(mAnswers[0].request.number, 43U);
    EXPECT_EQ(mAnswers[0].kind, RequestKind::BASAL_PROFILE);
    EXPECT_FALSE(mAnswers[0].accepted);
    EXPECT_EQ(mAnswers[0].reason, SafetyRejectReason::STALE_REQUEST);
    EXPECT_FLOAT_EQ(mService.getDeliveryLedger().getBasalTemplates().slot(2U).segments[0].rateUph, 0.5f);
    EXPECT_FLOAT_EQ(mService.getBasalScheduler().getProfile().segments[0].rateUph, 0.5f);
}

TEST_F(TherapyRequestTest, basalTemplateEdit_Should_AllowScreenEditOfInactiveSlotWithCurrentRevision)
{
    // Arrange: slot 1 is active at 3.0 U/h; configure inactive slot 2 at 0.5 U/h
    BasalProfile slot2 = mService.getDeliveryLedger().getBasalProfile();
    slot2.segments[0].rateUph = 0.5f;
    dispatchAndFlush(BasalProfileUpdate{slot2, {}, 2U});
    ASSERT_EQ(mSnapshot.activeBasalTemplate, 1U);
    mAnswers.clear();

    // Act 1: screen edits inactive slot 2 with the current revision
    BasalProfile editedSlot2 = slot2;
    editedSlot2.segments[0].rateUph = 1.25f;
    dispatchAndFlush(BasalProfileUpdate{editedSlot2, RequestId{RequestSource::PUMP_SCREEN, 44U}, 2U,
                                        mSnapshot.basalTemplateRevision});

    // Assert 1: accepted, slot 2 updated, active slot 1 and scheduler untouched
    ASSERT_EQ(mAnswers.size(), 1U);
    EXPECT_EQ(mAnswers[0].request.source, RequestSource::PUMP_SCREEN);
    EXPECT_EQ(mAnswers[0].request.number, 44U);
    EXPECT_TRUE(mAnswers[0].accepted);
    EXPECT_FLOAT_EQ(mService.getDeliveryLedger().getBasalTemplates().slot(2U).segments[0].rateUph, 1.25f);
    EXPECT_FLOAT_EQ(mService.getBasalScheduler().getProfile().segments[0].rateUph, 3.0f);
    mAnswers.clear();

    // Act 2: screen creates empty slot 3 with the current revision
    BasalProfile slot3{};
    slot3.segmentCount = 1U;
    slot3.segments[0] = BasalSegment{0U, 0.75f};
    dispatchAndFlush(
        BasalProfileUpdate{slot3, RequestId{RequestSource::PUMP_SCREEN, 45U}, 3U, mSnapshot.basalTemplateRevision});

    // Assert 2: accepted, slot 3 configured, active slot 1 still running
    ASSERT_EQ(mAnswers.size(), 1U);
    EXPECT_TRUE(mAnswers[0].accepted);
    EXPECT_NE(mSnapshot.configuredBasalTemplates & BasalProfileTemplates::maskFor(3U), 0U);
    EXPECT_FLOAT_EQ(mService.getDeliveryLedger().getBasalTemplates().slot(3U).segments[0].rateUph, 0.75f);
    EXPECT_EQ(mSnapshot.activeBasalTemplate, 1U);
}

TEST_F(TherapyRequestTest, basalTemplateActivateAndReset_Should_RejectStaleRevision_When_PhoneReplacesSlot)
{
    // Arrange: configure slot 2 at 0.5 U/h and capture the revision presented to the HMI
    BasalProfile slot2 = mService.getDeliveryLedger().getBasalProfile();
    slot2.segments[0].rateUph = 0.5f;
    dispatchAndFlush(BasalProfileUpdate{slot2, {}, 2U});
    ASSERT_EQ(mSnapshot.activeBasalTemplate, 1U);
    const uint32_t capturedRevision = mSnapshot.basalTemplateRevision;
    ASSERT_GT(capturedRevision, 0U);

    // Phone replaces slot 2 with 2.5 U/h ahead of the screen command
    BasalProfile phoneReplacement = slot2;
    phoneReplacement.segments[0].rateUph = 2.5f;
    dispatchAndFlush(BasalProfileUpdate{phoneReplacement, PHONE_REQUEST, 2U});
    ASSERT_GT(mSnapshot.basalTemplateRevision, capturedRevision);
    mAnswers.clear();

    // Act 1: stale screen activation carrying the pre-replacement revision must be rejected
    dispatchAndFlush(BasalTemplateActivate{2U, RequestId{RequestSource::PUMP_SCREEN, 46U}, capturedRevision});

    // Assert 1
    ASSERT_EQ(mAnswers.size(), 1U);
    EXPECT_EQ(mAnswers[0].request.source, RequestSource::PUMP_SCREEN);
    EXPECT_EQ(mAnswers[0].request.number, 46U);
    EXPECT_EQ(mAnswers[0].kind, RequestKind::BASAL_TEMPLATE_ACTIVATE);
    EXPECT_FALSE(mAnswers[0].accepted);
    EXPECT_EQ(mAnswers[0].reason, SafetyRejectReason::STALE_REQUEST);
    EXPECT_EQ(mSnapshot.activeBasalTemplate, 1U);
    EXPECT_FLOAT_EQ(mService.getBasalScheduler().getProfile().segments[0].rateUph, 3.0f);
    mAnswers.clear();

    // Act 2: stale screen reset carrying the pre-replacement revision must also be rejected
    dispatchAndFlush(BasalTemplateReset{BasalProfileTemplates::maskFor(2U), RequestId{RequestSource::PUMP_SCREEN, 47U},
                                        capturedRevision});

    // Assert 2
    ASSERT_EQ(mAnswers.size(), 1U);
    EXPECT_EQ(mAnswers[0].request.source, RequestSource::PUMP_SCREEN);
    EXPECT_EQ(mAnswers[0].request.number, 47U);
    EXPECT_EQ(mAnswers[0].kind, RequestKind::BASAL_TEMPLATE_RESET);
    EXPECT_FALSE(mAnswers[0].accepted);
    EXPECT_EQ(mAnswers[0].reason, SafetyRejectReason::STALE_REQUEST);
    EXPECT_NE(mSnapshot.configuredBasalTemplates & BasalProfileTemplates::maskFor(2U), 0U);
    EXPECT_FLOAT_EQ(mService.getDeliveryLedger().getBasalTemplates().slot(2U).segments[0].rateUph, 2.5f);
}

TEST_F(TherapyRequestTest, basalLimitReduction_Should_BeAtomicOnStorageFailure)
{
    // Arrange: failing the single THERAPY_CONFIG write leaves both limits and active basal unchanged.
    const float originalLimit = mService.getSafetySupervisor().getLimits().maxBasalRateUph;
    const float originalRate = mService.getBasalScheduler().getProfile().segments[0].rateUph;
    SafetyLimits lower = mService.getSafetySupervisor().getLimits();
    lower.maxBasalRateUph = 1.0f;
    mStorage.setFailNextWrite(true);
    dispatchAndFlush(SafetyLimitsUpdate{lower});

    ASSERT_FALSE(mRejections.empty());
    EXPECT_EQ(mRejections.back().reason, SafetyRejectReason::STORAGE_ERROR);
    EXPECT_FLOAT_EQ(mService.getSafetySupervisor().getLimits().maxBasalRateUph, originalLimit);
    EXPECT_FLOAT_EQ(mService.getBasalScheduler().getProfile().segments[0].rateUph, originalRate);

    // Act: retry commits both the lower limit and the clamped active profile in one THERAPY_CONFIG write.
    std::vector<uint32_t> writes;
    mStorage.setOnWrite([&writes](uint32_t key) { writes.push_back(key); });
    dispatchAndFlush(SafetyLimitsUpdate{lower});
    mStorage.setOnWrite(nullptr);

    ASSERT_FALSE(writes.empty());
    EXPECT_EQ(writes.front(), StorageKey::THERAPY_CONFIG);
    EXPECT_FLOAT_EQ(mService.getSafetySupervisor().getLimits().maxBasalRateUph, 1.0f);
    EXPECT_FLOAT_EQ(mService.getBasalScheduler().getProfile().segments[0].rateUph, 1.0f);

    // Act: raising the limit keeps the persisted clamped active rate across reboot.
    SafetyLimits raise = lower;
    raise.maxBasalRateUph = 5.0f;
    dispatchAndFlush(SafetyLimitsUpdate{raise});
    EXPECT_FLOAT_EQ(mService.getSafetySupervisor().getLimits().maxBasalRateUph, 5.0f);

    DeliveryLedger rebooted(mStorage);
    ASSERT_EQ(rebooted.init(), 0);
    EXPECT_FLOAT_EQ(rebooted.getBasalProfile().segments[0].rateUph, 1.0f);
}

TEST_F(TherapyRequestTest, resumeFromThePhone_Should_BeRefused_While_SomethingElseBlocks)
{
    // Arrange
    dispatchAndFlush(StopTherapy{});
    dispatchAndFlush(UsbConnectionStateChanged{true});
    mAnswers.clear();

    // Act and assert
    dispatchAndFlush(ResumeTherapy{PHONE_REQUEST});
    expectAnswer(RequestKind::RESUME_THERAPY, SafetyRejectReason::USB_WEAR_INTERLOCK);
    EXPECT_TRUE(mSnapshot.therapyStopped);

    dispatchAndFlush(UsbConnectionStateChanged{false});
    PumpStatus detached{};
    detached.reservoirAttached = false;
    mService.emitStatus(detached);
    dispatchAndFlush(ResumeTherapy{PHONE_REQUEST});
    expectAnswer(RequestKind::RESUME_THERAPY, SafetyRejectReason::RESERVOIR_DETACHED);
    EXPECT_TRUE(mSnapshot.therapyStopped);

    // The pump's own screen can resume first and solve the rest later
    dispatchAndFlush(ResumeTherapy{RequestId{RequestSource::PUMP_SCREEN, 0U}});
    EXPECT_FALSE(mSnapshot.therapyStopped);
    EXPECT_FALSE(mSnapshot.deliveryReady);
}

TEST(PumpServiceClassCAudioTest, snooze_Should_SilenceTheAlarmAndKeepTheLockout)
{
    // Arrange
    EventDispatcher disp;
    testing::NiceMock<MockPumpDevice> dev;
    InMemoryStorage storage;
    storeUtcTimeZone(storage);
    FakeClock clock{1700035200, 100};
    TestablePumpService svc(disp, dev, storage, clock);
    svc.init();
    disp.dispatch(PumpFaultEvent{AnnunciationType::OCCLUSION_DETECTED});
    svc.flushCommands();

    // Act and assert
    EXPECT_CALL(dev, stopAudioTone()).Times(1);
    disp.dispatch(AlarmSnooze{AnnunciationType::OCCLUSION_DETECTED});
    svc.flushCommands();
    EXPECT_TRUE(svc.getSafetySupervisor().hasFault(FaultLockoutFlags::OCCLUSION));
    clock.advance(annunciation_policy::SNOOZE_SEC);
    EXPECT_CALL(dev, playAudioTone(AudioTone::CRITICAL_ALARM)).Times(1);
    svc.tickAudio();
}

TEST_F(TherapyRequestTest, zeroTempBasal_Should_DeliverNothing_When_ItIsRenewedBetweenTicks)
{
    // Arrange
    mService.tickBasal();
    dispatchAndFlush(TempBasalRequest{0.0f, 30U, mClock.now(), PHONE_REQUEST});
    mAnswers.clear();

    // Act: the strict mock refuses any delivery
    for (int i = 0; i < 5; ++i)
    {
        mClock.advance(59);
        dispatchAndFlush(TempBasalRequest{0.0f, 30U, mClock.now(), PHONE_REQUEST, TempBasalStart::CHANGE_ONLY});
        expectAnswer(RequestKind::TEMP_BASAL, SafetyRejectReason::NONE);
        mClock.advance(1);
        mService.tickBasal();
    }

    // Assert: also not when it is cancelled
    mClock.advance(59);
    dispatchAndFlush(CancelTempBasal{PHONE_REQUEST});
    mClock.advance(1);
    mService.tickBasal();
    EXPECT_FLOAT_EQ(mService.getDeliveryLedger().getDeliveredTotals().basalUnits, 0.0f);
}

TEST_F(TherapyRequestTest, tempBasal_Should_KeepTheInsulinFromBeforeIt)
{
    // Arrange: 58 s at 3 U/h
    mService.tickBasal();
    mClock.advance(58);

    // Act: 30 s without insulin, then the last 2 s. The strict mock refuses a delivery that comes too early
    dispatchAndFlush(TempBasalRequest{0.0f, 30U, mClock.now(), PHONE_REQUEST});
    mClock.advance(30);
    dispatchAndFlush(CancelTempBasal{PHONE_REQUEST});
    mClock.advance(1);
    mService.tickBasal();
    mClock.advance(1);
    EXPECT_CALL(mMockDevice, onBolusRequest(::testing::FloatNear(0.05f, 1e-4f), _, _)).Times(1);
    mService.tickBasal();
}

TEST_F(TherapyRequestTest, basalProfile_Should_OnlyCountFromTheChange)
{
    // Arrange
    BasalProfile profile{};
    profile.segmentCount = 1U;
    dispatchAndFlush(BasalProfileUpdate{profile, PHONE_REQUEST});
    mAnswers.clear();
    mService.tickBasal();

    // Act: from 0 to 3 U/h, one second before the tick. The strict mock refuses any delivery
    mClock.advance(59);
    profile.segments[0].rateUph = 3.0f;
    dispatchAndFlush(BasalProfileUpdate{profile, PHONE_REQUEST});
    expectAnswer(RequestKind::BASAL_PROFILE, SafetyRejectReason::NONE);
    mClock.advance(1);
    mService.tickBasal();

    // Assert
    EXPECT_FLOAT_EQ(mService.getDeliveryLedger().getDeliveredTotals().basalUnits, 0.0f);
}

TEST_F(TherapyRequestTest, phoneRequests_Should_BeRefused_When_TheyWaitedTooLong)
{
    // Arrange
    dispatchAndFlush(StopTherapy{});
    mAnswers.clear();
    BasalProfile profile{};
    profile.segmentCount = 1U;
    const auto sendLate = [this](const auto &event) {
        k_sched_lock();
        mDispatcher.dispatch(event);
        mClock.advance(11);
        k_sched_unlock();
        mService.flushCommands();
    };

    // Act and assert
    sendLate(ResumeTherapy{PHONE_REQUEST});
    expectAnswer(RequestKind::RESUME_THERAPY, SafetyRejectReason::REQUEST_TOO_OLD);
    EXPECT_TRUE(mSnapshot.therapyStopped);
    sendLate(BasalProfileUpdate{profile, PHONE_REQUEST});
    expectAnswer(RequestKind::BASAL_PROFILE, SafetyRejectReason::REQUEST_TOO_OLD);
    EXPECT_FLOAT_EQ(mService.getDeliveryLedger().getBasalProfile().segments[0].rateUph, 3.0f);
    dispatchAndFlush(ResumeTherapy{PHONE_REQUEST});
    expectAnswer(RequestKind::RESUME_THERAPY, SafetyRejectReason::NONE);
    sendLate(TempBasalRequest{1.0f, 30U, mClock.now(), PHONE_REQUEST});
    expectAnswer(RequestKind::TEMP_BASAL, SafetyRejectReason::REQUEST_TOO_OLD);
    EXPECT_FALSE(mSnapshot.activeTbr.active);
    dispatchAndFlush(TempBasalRequest{1.0f, 30U, mClock.now(), PHONE_REQUEST});
    mAnswers.clear();
    sendLate(CancelTempBasal{PHONE_REQUEST});
    expectAnswer(RequestKind::CANCEL_TEMP_BASAL, SafetyRejectReason::REQUEST_TOO_OLD);
    EXPECT_TRUE(mSnapshot.activeTbr.active);

    // The user at the pump is still there
    sendLate(CancelTempBasal{});
    EXPECT_FALSE(mSnapshot.activeTbr.active);
}

TEST_F(TherapyRequestTest, phoneResume_Should_BeRefused_When_SavingTheStopTakesTooLong)
{
    // Arrange: the tone puts the command work ahead of the stop work, so the resume handles the stop
    int stopWrites = 0;
    mStorage.setOnWrite([this, &stopWrites](uint32_t key) {
        if (key == StorageKey::THERAPY_STOPPED && ++stopWrites == 1)
        {
            mClock.advance(45);
        }
    });
    k_sched_lock();
    mDispatcher.dispatch(HmiAudioRequest{AudioTone::HMI_CONFIRM});
    mDispatcher.dispatch(StopTherapy{});
    mAnswers.clear();
    mDispatcher.dispatch(ResumeTherapy{PHONE_REQUEST});

    // Act
    k_sched_unlock();
    mService.flushCommands();
    mStorage.setOnWrite(nullptr);

    // Assert: stopped now and after a restart
    expectAnswer(RequestKind::RESUME_THERAPY, SafetyRejectReason::REQUEST_TOO_OLD);
    EXPECT_EQ(stopWrites, 1);
    EXPECT_TRUE(mSnapshot.therapyStopped);
    DeliveryLedger restarted(mStorage);
    EXPECT_EQ(restarted.init(), 0);
    EXPECT_TRUE(restarted.isTherapyStopped());
}

TEST_F(TherapyRequestTest, bolus_Should_BeAtLeastTheMinimum)
{
    // Act and assert
    for (const float amount : {0.01f, 0.04f})
    {
        dispatchAndFlush(BolusRequest{amount, mClock.now(), PHONE_REQUEST});
        expectAnswer(RequestKind::BOLUS, SafetyRejectReason::BELOW_MIN_BOLUS);
    }
    EXPECT_EQ(mSnapshot.lastBolusId, 0U);
    EXPECT_CALL(mMockDevice, onBolusRequest(SafetyLimits::MIN_BOLUS_UNITS, _, _)).Times(1);
    dispatchAndFlush(BolusRequest{SafetyLimits::MIN_BOLUS_UNITS, mClock.now(), PHONE_REQUEST});
    expectAnswer(RequestKind::BOLUS, SafetyRejectReason::NONE);
    EXPECT_EQ(mSnapshot.lastBolusId, mSnapshot.activeBolusId);
}

namespace
{
    class HistoryTest : public TherapyRequestTest
    {
    protected:
        void SetUp() override
        {
            TherapyRequestTest::SetUp();
            mDispatcher.subscribe<HistoryPage>([this](const HistoryPage &page) { mPages.push_back(page); });
            mFirst = ledger().getNextLogSequence();
            EXPECT_CALL(mMockDevice, onBolusRequest(0.05f, _, _)).Times(::testing::AnyNumber()); // Basal
            EXPECT_CALL(mMockDevice, onStopBolusRequest()).Times(::testing::AnyNumber());
        }

        const DeliveryLedger &ledger()
        {
            return mService.getDeliveryLedger();
        }

        /// Entries of one type since the start of the test.
        std::vector<LedgerLogEntry> entries(LedgerEventType type)
        {
            std::vector<LedgerLogEntry> found{};
            for (size_t i = 0U; i < ledger().getLogCount(); ++i)
            {
                LedgerLogEntry entry{};
                EXPECT_TRUE(ledger().getLogEntry(i, entry));
                if (entry.sequence >= mFirst && entry.type == type)
                {
                    found.push_back(entry);
                }
            }
            return found;
        }

        void startTbr(float rate, uint16_t minutes)
        {
            TempBasalRequest request{};
            request.rateUph = rate;
            request.durationMinutes = minutes;
            request.timestamp = mClock.now();
            dispatchAndFlush(request);
        }

        std::vector<HistoryPage> mPages;
        uint32_t mFirst{0U};
    };
} // namespace

TEST_F(HistoryTest, bolus_Should_KeepItsSource_When_ProgrammedAndDelivered)
{
    // Act
    EXPECT_CALL(mMockDevice, onBolusRequest(1.0f, _, _)).Times(1);
    dispatchAndFlush(BolusRequest{1.0f, mClock.now(), PHONE_REQUEST, BolusActivationType::COMMANDED});
    finishDelivery(1.0f, 1.0f);

    // Assert
    const auto programmed = entries(LedgerEventType::BOLUS_PROGRAMMED);
    const auto delivered = entries(LedgerEventType::BOLUS_DELIVERED);
    ASSERT_EQ(programmed.size(), 1U);
    ASSERT_EQ(delivered.size(), 1U);
    EXPECT_EQ(programmed[0].detail, 0x5AU);
    EXPECT_EQ(delivered[0].detail, 0x5AU);
    EXPECT_EQ(programmed[0].code, delivered[0].code);
}

TEST_F(HistoryTest, abortedBolus_Should_SayWhetherAFaultEndedIt)
{
    for (const bool hasFault : {false, true})
    {
        // Arrange
        mFirst = ledger().getNextLogSequence();
        (void)startBolus(2.0f);
        if (hasFault)
        {
            mService.emitHardwareFault(AnnunciationType::MECHANICAL_ISSUE);
            mService.flushCommands();
        }

        // Act
        finishDelivery(2.0f, 0.5f);

        // Assert
        const auto aborted = entries(LedgerEventType::BOLUS_ABORTED);
        ASSERT_EQ(aborted.size(), 1U);
        EXPECT_EQ(history_detail::high(aborted[0].detail), hasFault ? 1U : 0U);
        EXPECT_FLOAT_EQ(aborted[0].units, 0.5f);
    }
}

TEST_F(HistoryTest, interruptedBasal_Should_CountInTheTotals_But_NotBeABolus)
{
    for (const float delivered : {0.02f, 0.0f})
    {
        // Arrange
        const float before = ledger().getDeliveredTotals().basalUnits;
        dispatchAndFlush(ResumeTherapy{});
        tickMinutes(2);
        ASSERT_TRUE(ledger().getInFlightDelivery().active);
        ASSERT_EQ(ledger().getInFlightDelivery().kind, DeliveryKind::BASAL);

        // Act
        dispatchAndFlush(StopTherapy{});
        finishDelivery(0.05f, delivered);

        // Assert
        EXPECT_TRUE(entries(LedgerEventType::BOLUS_ABORTED).empty());
        EXPECT_TRUE(entries(LedgerEventType::BOLUS_DELIVERED).empty());
        EXPECT_NEAR(ledger().getDeliveredTotals().basalUnits - before, delivered, 1e-4f);
    }
}

TEST_F(HistoryTest, page_Should_BeRefused_Until_TheNewestEntryIsSaved)
{
    // Arrange
    mStorage.setFailAllWrites(true);
    dispatchAndFlush(StopTherapy{});

    // Act
    dispatchAndFlush(RequestHistoryPage{mFirst});
    mStorage.setFailAllWrites(false);
    dispatchAndFlush(RequestHistoryPage{mFirst});

    // Assert
    ASSERT_EQ(mPages.size(), 2U);
    EXPECT_FALSE(mPages[0].valid);
    EXPECT_TRUE(mPages[1].valid);
}

TEST_F(HistoryTest, tempBasal_Should_BeOneEntryPerChange_WithTheRatesAroundIt)
{
    // Act: 0.5 U/h, changed after 10 minutes, canceled 5 minutes later
    tickMinutes(1);
    startTbr(0.5f, 30U);
    tickMinutes(10);
    startTbr(1.0f, 60U);
    tickMinutes(5);
    dispatchAndFlush(CancelTempBasal{});
    tickMinutes(2);

    // Assert
    const auto started = entries(LedgerEventType::TBR_STARTED);
    const auto changed = entries(LedgerEventType::TBR_CHANGED);
    const auto ended = entries(LedgerEventType::TBR_ENDED);
    ASSERT_EQ(started.size(), 1U);
    ASSERT_EQ(changed.size(), 1U);
    ASSERT_EQ(ended.size(), 1U);
    EXPECT_EQ(started[0].detail, history_detail::pack(3000U));
    EXPECT_EQ(started[0].code, 30U);
    EXPECT_FLOAT_EQ(changed[0].units, 1.0f);
    EXPECT_EQ(changed[0].detail, history_detail::pack(500U, 10U));
    EXPECT_FLOAT_EQ(ended[0].units, 1.0f);
    EXPECT_EQ(ended[0].code, 1U);
    EXPECT_EQ(ended[0].detail, history_detail::pack(3000U, 15U));
    EXPECT_LE(entries(LedgerEventType::BASAL_RATE_CHANGED).size(), 1U); // At most the scheduled rate itself
}

TEST_F(HistoryTest, tempBasal_Should_EndWithItsRealDuration_When_ItRunsOut)
{
    // Act
    tickMinutes(1);
    startTbr(0.5f, 30U);
    tickMinutes(32);

    // Assert
    const auto ended = entries(LedgerEventType::TBR_ENDED);
    ASSERT_EQ(ended.size(), 1U);
    EXPECT_FLOAT_EQ(ended[0].units, 0.5f);
    EXPECT_EQ(ended[0].code, 0U);
    EXPECT_EQ(ended[0].detail, history_detail::pack(3000U, 30U));
}

TEST_F(HistoryTest, tempBasal_Should_EndBeforeTheNextStarts_When_NoTickCameInBetween)
{
    // Act
    tickMinutes(1);
    startTbr(0.5f, 30U);
    tickMinutes(29);
    mClock.advance(90);
    startTbr(1.0f, 30U);

    // Assert
    const auto started = entries(LedgerEventType::TBR_STARTED);
    const auto ended = entries(LedgerEventType::TBR_ENDED);
    ASSERT_EQ(started.size(), 2U);
    ASSERT_EQ(ended.size(), 1U);
    EXPECT_LT(ended[0].sequence, started[1].sequence);
    EXPECT_TRUE(entries(LedgerEventType::TBR_CHANGED).empty());
}

TEST_F(HistoryTest, basalProfileUpdate_Should_LogOneTimeBlockEntryPerSegment)
{
    // Arrange
    BasalProfile profile{};
    profile.segmentCount = 2U;
    profile.segments[0] = {0U, 0.6f};
    profile.segments[1] = {480U, 1.2f};

    // Act
    dispatchAndFlush(BasalProfileUpdate{profile, {}});

    // Assert
    const auto blocks = entries(LedgerEventType::BASAL_PROFILE_BLOCK_CHANGED);
    ASSERT_EQ(blocks.size(), 2U);
    EXPECT_EQ(blocks[0].detail, history_detail::pack(1U, 1U));
    EXPECT_EQ(blocks[0].code, 480U);
    EXPECT_FLOAT_EQ(blocks[0].units, 0.6f);
    EXPECT_EQ(blocks[1].detail, history_detail::pack(2U, 1U));
    EXPECT_EQ(blocks[1].code, 960U);
    EXPECT_FLOAT_EQ(blocks[1].units, 1.2f);
}

TEST_F(HistoryTest, limitReductionThenActivation_Should_CommitBothProfilesAndHistoryOnce)
{
    // Arrange: only the active template is clamped when the limit falls.
    BasalProfile inactive = ledger().getBasalTemplates().activeProfile();
    inactive.segments[0].rateUph = 4.0f;
    dispatchAndFlush(BasalProfileUpdate{inactive, {}, 2U});
    mFirst = ledger().getNextLogSequence();
    SafetyLimits lower = mService.getSafetySupervisor().getLimits();
    lower.maxBasalRateUph = 1.0f;
    dispatchAndFlush(SafetyLimitsUpdate{lower});
    ASSERT_FLOAT_EQ(ledger().getBasalTemplates().slot(1U).segments[0].rateUph, 1.0f);
    ASSERT_FLOAT_EQ(ledger().getBasalTemplates().slot(2U).segments[0].rateUph, 4.0f);
    mAnswers.clear();

    // Act: activation clamps the selected target to the active limit and logs its history + activation.
    dispatchAndFlush(BasalTemplateActivate{2U, PHONE_REQUEST});

    // Assert
    expectAnswer(RequestKind::BASAL_TEMPLATE_ACTIVATE, SafetyRejectReason::NONE);
    const auto blocks = entries(LedgerEventType::BASAL_PROFILE_BLOCK_CHANGED);
    ASSERT_EQ(blocks.size(), 2U);
    EXPECT_EQ(blocks[0].detail, history_detail::pack(1U, 1U));
    EXPECT_EQ(blocks[1].detail, history_detail::pack(1U, 2U));
    EXPECT_FLOAT_EQ(blocks[0].units, 1.0f);
    EXPECT_FLOAT_EQ(blocks[1].units, 1.0f);
    const auto activated = entries(LedgerEventType::BASAL_TEMPLATE_ACTIVATED);
    ASSERT_EQ(activated.size(), 1U);
    EXPECT_EQ(activated[0].code, static_cast<uint16_t>(TemplateType::BASAL_RATE_PROFILE));
    EXPECT_EQ(activated[0].detail, history_detail::pack(1U, 2U));
    EXPECT_EQ(ledger().getBasalTemplates().activeTemplate, 2U);
    EXPECT_FLOAT_EQ(ledger().getBasalTemplates().slot(1U).segments[0].rateUph, 1.0f);
    EXPECT_FLOAT_EQ(ledger().getBasalTemplates().slot(2U).segments[0].rateUph, 1.0f);

    // Act and assert: a later increase and retry cannot restore stale rates or duplicate history.
    SafetyLimits raise = lower;
    raise.maxBasalRateUph = 5.0f;
    dispatchAndFlush(SafetyLimitsUpdate{raise});
    dispatchAndFlush(SafetyLimitsUpdate{raise});
    EXPECT_EQ(entries(LedgerEventType::BASAL_PROFILE_BLOCK_CHANGED).size(), 2U);

    DeliveryLedger rebooted(mStorage);
    ASSERT_EQ(rebooted.init(), 0);
    EXPECT_EQ(rebooted.getBasalTemplates().activeTemplate, 2U);
    EXPECT_FLOAT_EQ(rebooted.getBasalTemplates().slot(1U).segments[0].rateUph, 1.0f);
    EXPECT_FLOAT_EQ(rebooted.getBasalTemplates().slot(2U).segments[0].rateUph, 1.0f);
}

TEST_F(HistoryTest, smallManualClockChange_Should_FlagNextDailyTotal)
{
    // Arrange — set a valid timezone, deliver a bolus on day 1, and apply a 30 s manual clock change (< 60 s)
    TimeZoneSetting setting{};
    setting.source = TimeZoneSource::OTHER;
    setting.offsets.standardOffsetMinutes = 0;
    dispatchAndFlush(SetTimeZone{setting});
    (void)startBolus(1.0f);
    finishDelivery(1.0f, 1.0f);
    dispatchAndFlush(SetClock{mClock.now() + 30});

    // Act — advance past local midnight and acknowledge the wall-clock jump to roll over
    mClock.advance(86400);
    mService.tickBasal();
    dispatchAndFlush(ClockJumpAcknowledge{});

    // Assert
    const auto totals = entries(LedgerEventType::DAILY_TOTAL);
    ASSERT_FALSE(totals.empty());
    EXPECT_NE(totals.back().detail & DailyTotalDetail::DATE_TIME_CHANGED_FLAG, 0U);
}

TEST_F(HistoryTest, safetyLimitsClamp_Should_LogProfileBlockOnlyWhenProfileChanges)
{
    // Arrange — single-block profile at 3.0 U/h
    BasalProfile profile{};
    profile.segmentCount = 1U;
    profile.segments[0] = {0U, 3.0f};
    dispatchAndFlush(BasalProfileUpdate{profile, {}});
    ASSERT_EQ(entries(LedgerEventType::BASAL_PROFILE_BLOCK_CHANGED).size(), 1U);

    // Act — lower maxBasalRateUph to 2.0 U/h (clamps profile)
    SafetyLimits lower{};
    lower.maxBasalRateUph = 2.0f;
    dispatchAndFlush(SafetyLimitsUpdate{lower});

    // Assert — clamped profile is logged
    auto blocks = entries(LedgerEventType::BASAL_PROFILE_BLOCK_CHANGED);
    ASSERT_EQ(blocks.size(), 2U);
    EXPECT_FLOAT_EQ(blocks[1].units, 2.0f);

    // Act — start TBR at 2.0 U/h over a 1.0 U/h profile, then lower maxBasalRateUph to 1.5 U/h (TBR-only cancel)
    BasalProfile lowProfile{};
    lowProfile.segmentCount = 1U;
    lowProfile.segments[0] = {0U, 1.0f};
    dispatchAndFlush(BasalProfileUpdate{lowProfile, {}});
    ASSERT_EQ(entries(LedgerEventType::BASAL_PROFILE_BLOCK_CHANGED).size(), 3U);
    startTbr(2.0f, 30U);
    lower.maxBasalRateUph = 1.5f;
    dispatchAndFlush(SafetyLimitsUpdate{lower});

    // Assert — TBR-only cancellation does not log a new profile block event
    EXPECT_EQ(entries(LedgerEventType::BASAL_PROFILE_BLOCK_CHANGED).size(), 3U);
}

TEST_F(HistoryTest, tempBasal_Should_End_When_ALowerLimitCancelsIt)
{
    // Arrange
    tickMinutes(1);
    startTbr(4.0f, 30U);
    tickMinutes(5);
    finishDelivery(0.05f, 0.05f); // The pump refuses new limits during a dose
    SafetyLimitsUpdate update{mService.getSafetySupervisor().getLimits()};
    update.limits.maxBasalRateUph = 3.5f;

    // Act
    dispatchAndFlush(update);

    // Assert
    const auto ended = entries(LedgerEventType::TBR_ENDED);
    ASSERT_EQ(ended.size(), 1U);
    EXPECT_FLOAT_EQ(ended[0].units, 4.0f);
    EXPECT_EQ(ended[0].code, 1U);
    EXPECT_EQ(ended[0].detail, history_detail::pack(3000U, 5U));
}

TEST_F(HistoryTest, page_Should_ReturnTheEntriesInOrder)
{
    // Arrange: StopTherapy and ResumeTherapy each log THERAPY_STATE_CHANGED (2 IDS records each)
    dispatchAndFlush(StopTherapy{});
    dispatchAndFlush(ResumeTherapy{});
    const uint32_t end = ledger().getNextLogSequence();
    ASSERT_GE(end, 4U);

    // Act
    dispatchAndFlush(RequestHistoryPage{end - 4U});
    dispatchAndFlush(RequestHistoryPage{end});

    // Assert
    ASSERT_EQ(mPages.size(), 2U);
    EXPECT_TRUE(mPages[0].valid);
    EXPECT_EQ(mPages[0].firstSequence, end - 4U);
    ASSERT_EQ(mPages[0].count, 2U);
    EXPECT_EQ(mPages[0].entries[0].sequence, end - 4U);
    EXPECT_EQ(mPages[0].entries[1].sequence, end - 2U);
    EXPECT_TRUE(mPages[1].valid);
    EXPECT_EQ(mPages[1].count, 0U);
    EXPECT_EQ(mSnapshot.nextHistorySequence, end);
}

TEST_F(PumpServiceTest, IdleMagneticInterferencePausesDeliveryAndAutoRecoversWhenClean)
{
    // Arrange
    makePumpReady(120.0f);
    EXPECT_CALL(mMockDevice, checkMagneticField()).WillOnce(::testing::Return(MagneticCheckResult::ANOMALY));

    // Act — 60 s idle tick detects stray field
    mService.tickBasal();

    // Assert — fail-closed pause with WARNING, not yet persisted fault lockout
    EXPECT_TRUE(mService.getSafetySupervisor().isMagneticInterference());
    EXPECT_FALSE(mService.getSafetySupervisor().isFaulted());
    EXPECT_FALSE(mService.getSafetySupervisor().isDeliveryReady(mClock.now()));
    dispatchAndFlush(BolusRequest{1.0f, mClock.now()});
    ASSERT_FALSE(mRejections.empty());
    EXPECT_EQ(mRejections.back().reason, SafetyRejectReason::MAGNETIC_INTERFERENCE);

    // Act — magnet gone, but motor/sensor still disagree: must NOT auto-clear
    mClock.advance(60);
    EXPECT_CALL(mMockDevice, checkMagneticField()).WillOnce(::testing::Return(MagneticCheckResult::POSITION_MISMATCH));
    mService.tickBasal();

    // Assert
    EXPECT_TRUE(mService.getSafetySupervisor().isMagneticInterference());
    EXPECT_FALSE(mService.getSafetySupervisor().isDeliveryReady(mClock.now()));

    // Act — clean reading within tolerance: auto-clears warning and resumes delivery readiness
    mClock.advance(60);
    EXPECT_CALL(mMockDevice, checkMagneticField()).WillOnce(::testing::Return(MagneticCheckResult::OK));
    mService.tickBasal();

    // Assert
    EXPECT_FALSE(mService.getSafetySupervisor().isMagneticInterference());
    EXPECT_TRUE(mService.getSafetySupervisor().isDeliveryReady(mClock.now()));
    bool sawCancel = false;
    for (const auto &ann : mAnnunciations)
    {
        if (ann.annunciation == AnnunciationType::MAGNETIC_INTERFERENCE && ann.cancel)
        {
            sawCancel = true;
        }
    }
    EXPECT_TRUE(sawCancel);
}

TEST_F(PumpServiceTest, IdleMagneticInterferenceEscalatesToPersistedMagneticFaultAtFiveMinutes)
{
    // Arrange
    makePumpReady(120.0f);
    EXPECT_CALL(mMockDevice, checkMagneticField()).WillRepeatedly(::testing::Return(MagneticCheckResult::ANOMALY));

    // Act — t = 0: warning starts
    mService.tickBasal();
    EXPECT_TRUE(mService.getSafetySupervisor().isMagneticInterference());
    EXPECT_FALSE(mService.getSafetySupervisor().hasFault(FaultLockoutFlags::MAGNETIC));

    // Act — t = 240 s (< 5 min): still warning only
    mClock.advance(240);
    mService.tickBasal();
    EXPECT_TRUE(mService.getSafetySupervisor().isMagneticInterference());
    EXPECT_FALSE(mService.getSafetySupervisor().hasFault(FaultLockoutFlags::MAGNETIC));

    // Act — t = 300 s (5 min): escalates to persisted MAGNETIC_FAULT
    mClock.advance(60);
    mService.tickBasal();

    // Assert
    EXPECT_FALSE(mService.getSafetySupervisor().isMagneticInterference());
    EXPECT_TRUE(mService.getSafetySupervisor().hasFault(FaultLockoutFlags::MAGNETIC));
    EXPECT_NE(mService.getDeliveryLedger().getLatchedFaults() & FaultLockoutFlags::MAGNETIC, 0U);
    bool sawFault = false;
    for (const auto &ann : mAnnunciations)
    {
        if (ann.annunciation == AnnunciationType::MAGNETIC_FAULT && !ann.cancel)
        {
            sawFault = true;
        }
    }
    EXPECT_TRUE(sawFault);
}

TEST_F(PumpServiceTest, ActiveMagneticFaultLatchesImmediatelyAndClearMagneticFaultRequiresLiveSensorOk)
{
    // Arrange
    makePumpReady(120.0f);
    EXPECT_CALL(mMockDevice, onStopBolusRequest()).Times(1);

    // Act — hardware reports active-delivery magnetic anomaly
    mService.emitHardwareFault(AnnunciationType::MAGNETIC_FAULT);
    mService.flushCommands();

    // Assert
    EXPECT_TRUE(mService.getSafetySupervisor().hasFault(FaultLockoutFlags::MAGNETIC));
    EXPECT_NE(mService.getDeliveryLedger().getLatchedFaults() & FaultLockoutFlags::MAGNETIC, 0U);

    // Act — ClearMagneticFault while magnet is still present -> refused
    EXPECT_CALL(mMockDevice, checkMagneticField()).WillOnce(::testing::Return(MagneticCheckResult::ANOMALY));
    dispatchAndFlush(ClearMagneticFault{});

    // Assert
    EXPECT_TRUE(mService.getSafetySupervisor().hasFault(FaultLockoutFlags::MAGNETIC));
    ASSERT_FALSE(mRejections.empty());
    EXPECT_EQ(mRejections.back().reason, SafetyRejectReason::MAGNETIC_INTERFERENCE);

    // Act — ClearMagneticFault while plunger mismatch persists -> refused
    EXPECT_CALL(mMockDevice, checkMagneticField()).WillOnce(::testing::Return(MagneticCheckResult::POSITION_MISMATCH));
    dispatchAndFlush(ClearMagneticFault{});

    // Assert
    EXPECT_TRUE(mService.getSafetySupervisor().hasFault(FaultLockoutFlags::MAGNETIC));

    // Act — ClearMagneticFault once sensor is clean and within tolerance -> clears lockout
    EXPECT_CALL(mMockDevice, checkMagneticField()).WillOnce(::testing::Return(MagneticCheckResult::OK));
    dispatchAndFlush(ClearMagneticFault{});

    // Assert
    EXPECT_FALSE(mService.getSafetySupervisor().hasFault(FaultLockoutFlags::MAGNETIC));
    EXPECT_EQ(mService.getDeliveryLedger().getLatchedFaults() & FaultLockoutFlags::MAGNETIC, 0U);
    EXPECT_TRUE(mService.getSafetySupervisor().isDeliveryReady(mClock.now()));
}

TEST_F(PumpServiceTest, BootWithAnomalousHallReadingBlocksDeliveryAndDefersRebootReconciliation)
{
    // Arrange — persist an in-flight 2.0 U bolus starting at 150.0 U reservoir remaining, then reboot
    {
        DeliveryLedger preReboot(mStorage);
        ASSERT_EQ(preReboot.init(), 0);
        ASSERT_EQ(preReboot.savePlungerState(PlungerState{150.0f, true, true, true}), 0);
        ASSERT_EQ(preReboot.beginDelivery(DeliveryKind::BOLUS, 2.0f, 150.0f, 1700000000), 0);
    }

    TestablePumpService rebooted(mDispatcher, mMockDevice, mStorage, mClock);
    EXPECT_CALL(mMockDevice, init()).Times(1);
    rebooted.init();
    ASSERT_TRUE(rebooted.getDeliveryLedger().hasPendingReconciliation());

    // Act — boot status flags magnetic anomaly (no trusted reservoir level)
    PumpStatus bootStatus{};
    bootStatus.operationalState = OperationalState::STANDBY;
    bootStatus.reservoirAttached = true;
    bootStatus.calibrated = true;
    bootStatus.magneticAnomaly = true;
    rebooted.emitStatus(bootStatus);

    // Assert — delivery blocked from boot, reconciliation still pending (not corrupted)
    EXPECT_TRUE(rebooted.getSafetySupervisor().isMagneticInterference());
    EXPECT_FALSE(rebooted.getSafetySupervisor().isDeliveryReady(mClock.now()));
    EXPECT_TRUE(rebooted.getDeliveryLedger().hasPendingReconciliation());

    // Act — anomaly clears on next idle check and sensor returns trusted 149.0 U remaining (1.0 U delivered)
    mClock.advance(60);
    EXPECT_CALL(mMockDevice, checkMagneticField()).WillOnce(::testing::Return(MagneticCheckResult::OK));
    EXPECT_CALL(mMockDevice, readTrustedReservoirLevel()).WillOnce(::testing::Return(149.0f));
    rebooted.tickBasal();

    // Assert — reconciliation finalized cleanly with 1.0 U delivered, warning cleared
    EXPECT_FALSE(rebooted.getDeliveryLedger().hasPendingReconciliation());
    EXPECT_FLOAT_EQ(rebooted.getDeliveryLedger().getDeliveredTotals().bolusUnits, 1.0f);
    EXPECT_FALSE(rebooted.getSafetySupervisor().isMagneticInterference());
}

TEST_F(PumpServiceTest, HardwareFaultBeforeCompletedBolusProgressCommitsErrorAbortAndBlocksDeliveryReady)
{
    const AnnunciationType faults[] = {
        AnnunciationType::MAGNETIC_FAULT,
        AnnunciationType::OCCLUSION_DETECTED,
        AnnunciationType::MECHANICAL_ISSUE,
    };

    for (const AnnunciationType fault : faults)
    {
        // Arrange — fresh service per fault type
        InMemoryStorage storage;
        storeUtcTimeZone(storage);
        FakeClock fakeClock{1700006400 + 8 * 3600};
        ::testing::StrictMock<MockPumpDevice> device;
        allowAudioCalls(device);
        EventDispatcher dispatcher;
        PumpTherapySnapshot lastSnapshot{};
        dispatcher.subscribe<PumpTherapySnapshot>([&](const PumpTherapySnapshot &s) { lastSnapshot = s; });

        TestablePumpService service(dispatcher, device, storage, fakeClock);
        EXPECT_CALL(device, init()).Times(1);
        service.init();

        PumpStatus ready{};
        ready.reservoirAttached = true;
        ready.reservoirLevel = SFloat(150.0f);
        ready.primed = true;
        ready.calibrated = true;
        ready.operationalState = OperationalState::READY;
        service.emitStatus(ready);

        EXPECT_CALL(device, onBolusRequest(::testing::FloatNear(1.0f, 1e-4f), _, _)).Times(1);
        dispatcher.dispatch(BolusRequest{1.0f, fakeClock.now()});
        service.flushCommands();

        // Act — replay device callback order: hardwareFaultDetected BEFORE completed bolusProgressUpdate
        EXPECT_CALL(device, onStopBolusRequest()).Times(1);
        service.emitHardwareFault(fault);

        BolusProgressUpdate done{};
        done.requestedAmount = 1.0f;
        done.requestedTimestamp = fakeClock.now();
        done.deliveredAmount = 0.25f;
        done.deliveredTimestamp = fakeClock.now();
        done.completed = true;
        service.emitBolusProgress(done);

        // Assert — deliveryReady must ALREADY be false on completion, and BOLUS_ABORTED must have byFault=1
        EXPECT_FALSE(lastSnapshot.deliveryReady);
        EXPECT_TRUE(service.getSafetySupervisor().isFaulted());
        EXPECT_FLOAT_EQ(service.getDeliveryLedger().getDeliveredTotals().bolusUnits, 0.25f);

        bool foundFaultAbort = false;
        const DeliveryLedger &ledger = service.getDeliveryLedger();
        for (size_t i = 0U; i < ledger.getLogCount(); ++i)
        {
            LedgerLogEntry entry{};
            ASSERT_TRUE(ledger.getLogEntry(i, entry));
            if (entry.type == LedgerEventType::BOLUS_ABORTED)
            {
                EXPECT_EQ(history_detail::high(entry.detail), 1U); // byFault = true -> exported as ERROR_ABORT
                EXPECT_FLOAT_EQ(entry.units, 0.25f);
                foundFaultAbort = true;
            }
        }
        EXPECT_TRUE(foundFaultAbort);
        service.flushCommands();
    }
}

TEST_F(PumpServiceTest, UnavailableMagneticCheckDoesNotClearWarningOrFaultAndAllowsInitialSetup)
{
    // Arrange — initial setup (uncalibrated / unknown motor position): UNAVAILABLE must not raise warning
    makePumpReady(120.0f);
    EXPECT_CALL(mMockDevice, checkMagneticField()).WillOnce(::testing::Return(MagneticCheckResult::UNAVAILABLE));

    // Act
    mService.tickBasal();

    // Assert
    EXPECT_FALSE(mService.getSafetySupervisor().isMagneticInterference());
    EXPECT_TRUE(mService.getSafetySupervisor().isDeliveryReady(mClock.now()));

    // Act — anomaly raises warning; subsequent UNAVAILABLE must NOT clear it
    mClock.advance(60);
    EXPECT_CALL(mMockDevice, checkMagneticField()).WillOnce(::testing::Return(MagneticCheckResult::ANOMALY));
    mService.tickBasal();
    EXPECT_TRUE(mService.getSafetySupervisor().isMagneticInterference());

    mClock.advance(60);
    EXPECT_CALL(mMockDevice, checkMagneticField()).WillOnce(::testing::Return(MagneticCheckResult::UNAVAILABLE));
    mService.tickBasal();
    EXPECT_TRUE(mService.getSafetySupervisor().isMagneticInterference());

    // Act — latch durable magnetic fault; ClearMagneticFault must refuse UNAVAILABLE
    EXPECT_CALL(mMockDevice, onStopBolusRequest()).Times(1);
    mService.emitHardwareFault(AnnunciationType::MAGNETIC_FAULT);
    mService.flushCommands();
    EXPECT_TRUE(mService.getSafetySupervisor().hasFault(FaultLockoutFlags::MAGNETIC));

    EXPECT_CALL(mMockDevice, checkMagneticField()).WillOnce(::testing::Return(MagneticCheckResult::UNAVAILABLE));
    dispatchAndFlush(ClearMagneticFault{});

    // Assert — lockout remains latched
    EXPECT_TRUE(mService.getSafetySupervisor().hasFault(FaultLockoutFlags::MAGNETIC));
}

TEST_F(PumpServiceTest, BootWithoutCalibrationDoesNotReconcileAndAllowsRetractRecovery)
{
    // Arrange — in-flight 2.0 U bolus starting at 150.0 U, then reboot with calibration missing
    {
        DeliveryLedger preReboot(mStorage);
        ASSERT_EQ(preReboot.init(), 0);
        ASSERT_EQ(preReboot.savePlungerState(PlungerState{150.0f, true, true, true}), 0);
        ASSERT_EQ(preReboot.beginDelivery(DeliveryKind::BOLUS, 2.0f, 150.0f, 1700000000), 0);
    }

    EventDispatcher dispatcher;
    std::vector<SafetyRejectionEvent> rejections;
    PumpTherapySnapshot lastSnapshot{};
    dispatcher.subscribe<SafetyRejectionEvent>([&](const SafetyRejectionEvent &ev) { rejections.push_back(ev); });
    dispatcher.subscribe<PumpTherapySnapshot>([&](const PumpTherapySnapshot &s) { lastSnapshot = s; });

    TestablePumpService rebooted(dispatcher, mMockDevice, mStorage, mClock);
    EXPECT_CALL(mMockDevice, init()).Times(1);
    rebooted.init();

    // Act — uncalibrated boot status (even if a stale reservoirLevel is present) must NOT reconcile
    PumpStatus bootStatus{};
    bootStatus.operationalState = OperationalState::STANDBY;
    bootStatus.reservoirAttached = true;
    bootStatus.reservoirLevel = SFloat(100.0f);
    bootStatus.calibrated = false;
    rebooted.emitStatus(bootStatus);

    // Assert — reconciliation still pending, not ready, Prime blocked, Retract allowed for calibration recovery
    EXPECT_TRUE(rebooted.getDeliveryLedger().hasPendingReconciliation());
    EXPECT_FLOAT_EQ(rebooted.getDeliveryLedger().getDeliveredTotals().bolusUnits, 0.0f);
    EXPECT_FALSE(lastSnapshot.deliveryReady);

    dispatcher.dispatch(PrimeRequest{});
    rebooted.flushCommands();
    ASSERT_FALSE(rejections.empty());
    EXPECT_EQ(rejections.back().reason, SafetyRejectReason::NOT_CALIBRATED);

    EXPECT_CALL(mMockDevice, onRetractRequest()).Times(1);
    dispatcher.dispatch(RetractRequest{});
    rebooted.flushCommands();
}

TEST_F(PumpServiceTest, PendingReconciliationBlocksPrimeRetractAndFailedRecoveryUntilResolved)
{
    // Arrange — in-flight 2.0 U bolus starting at 150.0 U, then reboot with magnetic anomaly
    {
        DeliveryLedger preReboot(mStorage);
        ASSERT_EQ(preReboot.init(), 0);
        ASSERT_EQ(preReboot.savePlungerState(PlungerState{150.0f, true, true, true}), 0);
        ASSERT_EQ(preReboot.beginDelivery(DeliveryKind::BOLUS, 2.0f, 150.0f, 1700000000), 0);
    }

    EventDispatcher dispatcher;
    PumpTherapySnapshot lastSnapshot{};
    dispatcher.subscribe<PumpTherapySnapshot>([&](const PumpTherapySnapshot &s) { lastSnapshot = s; });

    TestablePumpService rebooted(dispatcher, mMockDevice, mStorage, mClock);
    EXPECT_CALL(mMockDevice, init()).Times(1);
    rebooted.init();

    PumpStatus bootStatus{};
    bootStatus.operationalState = OperationalState::STANDBY;
    bootStatus.reservoirAttached = true;
    bootStatus.calibrated = true;
    bootStatus.magneticAnomaly = true;
    rebooted.emitStatus(bootStatus);

    // Act — checkMagneticField() returns OK, but follow-up readTrustedReservoirLevel() fails (nullopt)
    mClock.advance(60);
    EXPECT_CALL(mMockDevice, checkMagneticField()).WillOnce(::testing::Return(MagneticCheckResult::OK));
    EXPECT_CALL(mMockDevice, readTrustedReservoirLevel()).WillOnce(::testing::Return(std::nullopt));
    rebooted.tickBasal();

    // Assert — warning must remain active, deliveryReady false, Prime and Retract blocked
    EXPECT_TRUE(rebooted.getDeliveryLedger().hasPendingReconciliation());
    EXPECT_TRUE(rebooted.getSafetySupervisor().isMagneticInterference());
    EXPECT_FALSE(lastSnapshot.deliveryReady);

    dispatcher.dispatch(PrimeRequest{});
    rebooted.flushCommands();
    dispatcher.dispatch(RetractRequest{});
    rebooted.flushCommands();
    // StrictMock verifies neither onPrimeRequest() nor onRetractRequest() was called

    // Act — escalate to durable MAGNETIC_FAULT, then attempt ClearMagneticFault with failed level read
    EXPECT_CALL(mMockDevice, onStopBolusRequest()).Times(1);
    rebooted.emitHardwareFault(AnnunciationType::MAGNETIC_FAULT);
    rebooted.flushCommands();
    ASSERT_TRUE(rebooted.getSafetySupervisor().hasFault(FaultLockoutFlags::MAGNETIC));

    EXPECT_CALL(mMockDevice, checkMagneticField()).WillOnce(::testing::Return(MagneticCheckResult::OK));
    EXPECT_CALL(mMockDevice, readTrustedReservoirLevel()).WillOnce(::testing::Return(std::nullopt));
    dispatcher.dispatch(ClearMagneticFault{});
    rebooted.flushCommands();

    // Assert — ClearMagneticFault refused while reconciliation could not complete
    EXPECT_TRUE(rebooted.getSafetySupervisor().hasFault(FaultLockoutFlags::MAGNETIC));
    EXPECT_TRUE(rebooted.getDeliveryLedger().hasPendingReconciliation());

    // Act — ClearMagneticFault succeeds once trusted reading (149.0 U) is available
    EXPECT_CALL(mMockDevice, checkMagneticField()).WillOnce(::testing::Return(MagneticCheckResult::OK));
    EXPECT_CALL(mMockDevice, readTrustedReservoirLevel()).WillOnce(::testing::Return(149.0f));
    dispatcher.dispatch(ClearMagneticFault{});
    rebooted.flushCommands();

    // Assert — reconciliation finalized (1.0 U) and fault cleared
    EXPECT_FALSE(rebooted.getDeliveryLedger().hasPendingReconciliation());
    EXPECT_FLOAT_EQ(rebooted.getDeliveryLedger().getDeliveredTotals().bolusUnits, 1.0f);
    EXPECT_FALSE(rebooted.getSafetySupervisor().hasFault(FaultLockoutFlags::MAGNETIC));
}

TEST_F(PumpServiceTest, UncalibratedRetractResolvesPendingDeliveryBeforeCalibrationMotion)
{
    // Arrange — 2.0 U in-flight bolus starting at 150.0 U, then reboot uncalibrated
    {
        DeliveryLedger preReboot(mStorage);
        ASSERT_EQ(preReboot.init(), 0);
        ASSERT_EQ(preReboot.savePlungerState(PlungerState{150.0f, true, true, true}), 0);
        ASSERT_EQ(preReboot.beginDelivery(DeliveryKind::BOLUS, 2.0f, 150.0f, 1700000000), 0);
    }

    EventDispatcher dispatcher;
    TestablePumpService rebooted(dispatcher, mMockDevice, mStorage, mClock);
    EXPECT_CALL(mMockDevice, init()).Times(1);
    rebooted.init();

    PumpStatus uncalBoot{};
    uncalBoot.operationalState = OperationalState::STANDBY;
    uncalBoot.reservoirAttached = true;
    uncalBoot.calibrated = false;
    rebooted.emitStatus(uncalBoot);
    ASSERT_TRUE(rebooted.getDeliveryLedger().hasPendingReconciliation());

    // Act — uncalibrated Retract triggers conservative reconciliation before moving the plunger
    EXPECT_CALL(mMockDevice, onRetractRequest()).Times(1);
    dispatcher.dispatch(RetractRequest{});
    rebooted.flushCommands();

    // Assert — pending delivery resolved conservatively at 2.0 U before motion
    EXPECT_FALSE(rebooted.getDeliveryLedger().hasPendingReconciliation());
    EXPECT_FLOAT_EQ(rebooted.getDeliveryLedger().getDeliveredTotals().bolusUnits, 2.0f);

    // Act — normal return to home at 300.0 U calibrated does not re-account the old dose
    PumpStatus retractHome{};
    retractHome.operationalState = OperationalState::STANDBY;
    retractHome.reservoirAttached = true;
    retractHome.calibrated = true;
    retractHome.retractCompleted = true;
    retractHome.reservoirLevel = SFloat(300.0f);
    rebooted.emitStatus(retractHome);

    EXPECT_FLOAT_EQ(rebooted.getDeliveryLedger().getDeliveredTotals().bolusUnits, 2.0f);

    // Act — simulated power cut during calibration sweep (reboot calibrated at 0.0 U remaining)
    EventDispatcher postCutDispatcher;
    TestablePumpService postCut(postCutDispatcher, mMockDevice, mStorage, mClock);
    EXPECT_CALL(mMockDevice, init()).Times(1);
    postCut.init();

    PumpStatus zeroCalStatus{};
    zeroCalStatus.operationalState = OperationalState::STANDBY;
    zeroCalStatus.reservoirAttached = true;
    zeroCalStatus.calibrated = true;
    zeroCalStatus.reservoirLevel = SFloat(0.0f);
    EXPECT_CALL(mMockDevice, onStopBolusRequest()).Times(1);
    postCut.emitStatus(zeroCalStatus);

    // Assert — calibration sweep at 0.0 U is NOT counted as 150.0 U delivered
    EXPECT_FALSE(postCut.getDeliveryLedger().hasPendingReconciliation());
    EXPECT_FLOAT_EQ(postCut.getDeliveryLedger().getDeliveredTotals().bolusUnits, 2.0f);
}

TEST_F(PumpServiceTest, UncalibratedRetractRetryPreservesSingleBrownoutReconciledHistoryEntry)
{
    // Arrange — 2.0 U in-flight bolus starting at 150.0 U, then reboot uncalibrated
    {
        DeliveryLedger preReboot(mStorage);
        ASSERT_EQ(preReboot.init(), 0);
        ASSERT_EQ(preReboot.savePlungerState(PlungerState{150.0f, true, true, true}), 0);
        ASSERT_EQ(preReboot.beginDelivery(DeliveryKind::BOLUS, 2.0f, 150.0f, 1700000000), 0);
    }

    EventDispatcher dispatcher;
    TestablePumpService rebooted(dispatcher, mMockDevice, mStorage, mClock);
    EXPECT_CALL(mMockDevice, init()).Times(1);
    rebooted.init();

    PumpStatus uncalBoot{};
    uncalBoot.operationalState = OperationalState::STANDBY;
    uncalBoot.reservoirAttached = true;
    uncalBoot.calibrated = false;
    rebooted.emitStatus(uncalBoot);
    ASSERT_TRUE(rebooted.getDeliveryLedger().hasPendingReconciliation());

    // Act — first Retract fails persistHistory() once -> motion blocked, still pending
    mStorage.setFailNextWrite(true);
    dispatcher.dispatch(RetractRequest{});
    rebooted.flushCommands();

    // Assert — pending reconciliation remains active and onRetractRequest() was not called (StrictMock)
    EXPECT_TRUE(rebooted.getDeliveryLedger().hasPendingReconciliation());

    // Act — retry Retract without rebooting -> persists 2.0 U and logs BROWNOUT_RECONCILED once
    EXPECT_CALL(mMockDevice, onRetractRequest()).Times(1);
    dispatcher.dispatch(RetractRequest{});
    rebooted.flushCommands();

    // Assert — reload from storage and verify 2.0 U total and exactly 1 BROWNOUT_RECONCILED entry
    EXPECT_FALSE(rebooted.getDeliveryLedger().hasPendingReconciliation());
    {
        DeliveryLedger reloaded(mStorage);
        ASSERT_EQ(reloaded.init(), 0);
        ASSERT_TRUE(reloaded.ensureLogComplete());
        EXPECT_FALSE(reloaded.hasPendingReconciliation());
        EXPECT_FLOAT_EQ(reloaded.getDeliveredTotals().bolusUnits, 2.0f);

        size_t reconciledCount = 0U;
        for (size_t i = 0U; i < reloaded.getLogCount(); ++i)
        {
            LedgerLogEntry entry{};
            ASSERT_TRUE(reloaded.getLogEntry(i, entry));
            if (entry.type == LedgerEventType::BROWNOUT_RECONCILED)
            {
                EXPECT_FLOAT_EQ(entry.units, 2.0f);
                ++reconciledCount;
            }
        }
        EXPECT_EQ(reconciledCount, 1U);
    }
}

TEST_F(PumpServiceTest, ClearMagneticFaultRetainsDurableFaultWhenReconciliationPersistFails)
{
    // Arrange — 2.0 U in-flight bolus at 150.0 U, reboot into magnetic anomaly and escalate to durable fault
    {
        DeliveryLedger preReboot(mStorage);
        ASSERT_EQ(preReboot.init(), 0);
        ASSERT_EQ(preReboot.savePlungerState(PlungerState{150.0f, true, true, true}), 0);
        ASSERT_EQ(preReboot.beginDelivery(DeliveryKind::BOLUS, 2.0f, 150.0f, 1700000000), 0);
    }

    EventDispatcher dispatcher;
    TestablePumpService rebooted(dispatcher, mMockDevice, mStorage, mClock);
    EXPECT_CALL(mMockDevice, init()).Times(1);
    rebooted.init();

    PumpStatus bootStatus{};
    bootStatus.operationalState = OperationalState::STANDBY;
    bootStatus.reservoirAttached = true;
    bootStatus.calibrated = true;
    bootStatus.magneticAnomaly = true;
    rebooted.emitStatus(bootStatus);

    EXPECT_CALL(mMockDevice, onStopBolusRequest()).Times(1);
    rebooted.emitHardwareFault(AnnunciationType::MAGNETIC_FAULT);
    rebooted.flushCommands();
    ASSERT_TRUE(rebooted.getSafetySupervisor().hasFault(FaultLockoutFlags::MAGNETIC));

    // Act — ClearMagneticFault with OK + 149.0 U, but persistHistory() fails once
    mStorage.setFailNextWrite(true);
    EXPECT_CALL(mMockDevice, checkMagneticField()).WillOnce(::testing::Return(MagneticCheckResult::OK));
    EXPECT_CALL(mMockDevice, readTrustedReservoirLevel()).WillOnce(::testing::Return(149.0f));
    dispatcher.dispatch(ClearMagneticFault{});
    rebooted.flushCommands();

    // Assert — pending reconciliation remains true and BOTH live and stored MAGNETIC fault bits remain set
    EXPECT_TRUE(rebooted.getDeliveryLedger().hasPendingReconciliation());
    EXPECT_TRUE(rebooted.getSafetySupervisor().hasFault(FaultLockoutFlags::MAGNETIC));
    {
        DeliveryLedger persistedCheck(mStorage);
        ASSERT_EQ(persistedCheck.init(), 0);
        EXPECT_NE(persistedCheck.getLatchedFaults() & FaultLockoutFlags::MAGNETIC, 0U);
        EXPECT_TRUE(persistedCheck.hasPendingReconciliation());
    }

    // Act — retry ClearMagneticFault once storage succeeds
    EXPECT_CALL(mMockDevice, checkMagneticField()).WillOnce(::testing::Return(MagneticCheckResult::OK));
    EXPECT_CALL(mMockDevice, readTrustedReservoirLevel()).WillOnce(::testing::Return(149.0f));
    dispatcher.dispatch(ClearMagneticFault{});
    rebooted.flushCommands();

    // Assert — reconciliation completes, 1.0 U recorded exactly once, and fault clears in RAM and storage
    EXPECT_FALSE(rebooted.getDeliveryLedger().hasPendingReconciliation());
    EXPECT_FLOAT_EQ(rebooted.getDeliveryLedger().getDeliveredTotals().bolusUnits, 1.0f);
    EXPECT_FALSE(rebooted.getSafetySupervisor().hasFault(FaultLockoutFlags::MAGNETIC));
    {
        DeliveryLedger persistedCheck(mStorage);
        ASSERT_EQ(persistedCheck.init(), 0);
        EXPECT_EQ(persistedCheck.getLatchedFaults() & FaultLockoutFlags::MAGNETIC, 0U);
        EXPECT_FALSE(persistedCheck.hasPendingReconciliation());
        EXPECT_FLOAT_EQ(persistedCheck.getDeliveredTotals().bolusUnits, 1.0f);
    }
}

TEST_F(PumpServiceTest, ExplicitCalibrationRequiresRetractForwardsProgressAndSupportsStop)
{
    // Arrange
    SafetyRejectionEvent lastRejection{};
    int rejectionCount = 0;
    CalibrationProgressUpdate lastCal{};
    int calCount = 0;
    PumpTherapySnapshot lastSnap{};
    mDispatcher.subscribe<SafetyRejectionEvent>([&](const SafetyRejectionEvent &ev) {
        lastRejection = ev;
        ++rejectionCount;
    });
    mDispatcher.subscribe<CalibrationProgressUpdate>([&](const CalibrationProgressUpdate &ev) {
        lastCal = ev;
        ++calCount;
    });
    mDispatcher.subscribe<PumpTherapySnapshot>([&](const PumpTherapySnapshot &snap) { lastSnap = snap; });

    // Act — calibrate before retracting must be rejected with PLUNGER_NOT_RETRACTED
    dispatchAndFlush(CalibrateRequest{});

    // Assert
    EXPECT_EQ(rejectionCount, 1);
    EXPECT_EQ(lastRejection.reason, SafetyRejectReason::PLUNGER_NOT_RETRACTED);
    EXPECT_FALSE(mService.getSafetySupervisor().isPlungerRetracted());

    // Act — retract completes cleanly
    EXPECT_CALL(mMockDevice, onRetractRequest()).Times(1);
    dispatchAndFlush(RetractRequest{});
    PumpStatus retracted{};
    retracted.operationalState = OperationalState::STANDBY;
    retracted.retractCompleted = true;
    retracted.calibrated = false;
    mService.emitStatus(retracted);

    // Assert — snapshot reports plungerRetracted=true
    EXPECT_TRUE(lastSnap.plungerRetracted);

    // Act — explicit CalibrateRequest is now accepted, enters CALIBRATING, and clears plungerRetracted
    EXPECT_CALL(mMockDevice, onCalibrateRequest()).Times(1);
    dispatchAndFlush(CalibrateRequest{});
    EXPECT_EQ(lastSnap.activeMode, PumpActiveMode::CALIBRATING);
    EXPECT_FALSE(lastSnap.plungerRetracted);

    // Act — mid-sweep progress update keeps CALIBRATING; StopBolus aborts and completion returns to IDLE
    mService.emitCalibrationProgress(CalibrationProgressUpdate{45U, false, CalibrationOutcome::NONE});
    EXPECT_EQ(calCount, 1);
    EXPECT_EQ(lastCal.percent, 45U);
    EXPECT_EQ(lastSnap.activeMode, PumpActiveMode::CALIBRATING);

    EXPECT_CALL(mMockDevice, onStopBolusRequest()).Times(1);
    mDispatcher.dispatch(StopBolus{});
    mService.emitCalibrationProgress(CalibrationProgressUpdate{45U, true, CalibrationOutcome::ABORTED});

    // Assert — back to IDLE with ABORTED outcome dispatched
    EXPECT_EQ(calCount, 2);
    EXPECT_TRUE(lastCal.completed);
    EXPECT_EQ(lastCal.outcome, CalibrationOutcome::ABORTED);
    EXPECT_EQ(lastSnap.activeMode, PumpActiveMode::IDLE);
}

TEST_F(PumpServiceTest, StopSupersedesQueuedRetractAndFollowsUpStopDuringRetractingSnapshot)
{
    // Arrange — queued RetractRequest superseded by StopBolus must not start retract
    EXPECT_CALL(mMockDevice, onStopBolusRequest()).Times(1);

    // Act
    mDispatcher.dispatch(RetractRequest{});
    mDispatcher.dispatch(StopBolus{});
    mService.flushCommands();

    // Assert
    EXPECT_EQ(mService.getSafetySupervisor().getActiveMode(), PumpActiveMode::IDLE);

    // Arrange — StopBolus dispatched synchronously from RETRACTING snapshot must trigger a follow-up Stop after start
    bool dispatchedStopInSnapshot = false;
    mDispatcher.subscribe<PumpTherapySnapshot>([&](const PumpTherapySnapshot &snap) {
        if (!dispatchedStopInSnapshot && snap.activeMode == PumpActiveMode::RETRACTING)
        {
            dispatchedStopInSnapshot = true;
            mDispatcher.dispatch(StopBolus{});
        }
    });
    {
        ::testing::InSequence seq;
        EXPECT_CALL(mMockDevice, onStopBolusRequest()).Times(1);
        EXPECT_CALL(mMockDevice, onRetractRequest()).Times(1);
        EXPECT_CALL(mMockDevice, onStopBolusRequest()).Times(1);
    }

    // Act
    dispatchAndFlush(RetractRequest{});

    // Assert
    EXPECT_TRUE(dispatchedStopInSnapshot);
}

TEST_F(PumpServiceTest, StorageFaultReset_Should_StopTherapyWhenLimitsDamagedAndPreserveWhenTemporarilyUnreadable)
{
    // Case 1: damaged limits -> reset sets CHILD defaults and stops therapy
    {
        InMemoryStorage storage;
        storeUtcTimeZone(storage);
        {
            DeliveryLedger setup(storage);
            ASSERT_EQ(setup.init(), 0);
            SafetyLimits adult{};
            adult.maxSingleBolusUnits = 15.0f;
            adult.maxHourlyDeliveryUnits = 20.0f;
            adult.maxBasalRateUph = 4.0f;
            ASSERT_EQ(setup.saveSafetyLimits(adult), 0);
            BasalProfile profile{};
            profile.segmentCount = 1U;
            profile.segments[0] = BasalSegment{0U, 2.5f};
            ASSERT_EQ(setup.saveBasalProfile(profile), 0);
        }
        storage.flipBit(StorageKey::THERAPY_CONFIG, 10U, 0x01U);

        EventDispatcher disp;
        ::testing::NiceMock<MockPumpDevice> dev;
        FakeClock clock{1700000000};
        TestablePumpService svc(disp, dev, storage, clock);
        allowAudioCalls(dev);
        svc.init();
        ASSERT_TRUE(svc.getSafetySupervisor().hasFault(FaultLockoutFlags::STORAGE));

        // Act
        disp.dispatch(StorageFaultReset{});
        svc.flushCommands();

        // Assert
        EXPECT_FALSE(svc.getSafetySupervisor().hasFault(FaultLockoutFlags::STORAGE));
        EXPECT_TRUE(svc.getSafetySupervisor().isTherapyStopped());
        EXPECT_LE(svc.getDeliveryLedger().getBasalProfile().segments[0].rateUph,
                  svc.getSafetySupervisor().getLimits().maxBasalRateUph);
    }

    // Case 2: temporary read error on limits -> reset stays locked while unreadable, then preserves limits
    {
        InMemoryStorage storage;
        storeUtcTimeZone(storage);
        {
            DeliveryLedger setup(storage);
            ASSERT_EQ(setup.init(), 0);
            SafetyLimits tight{};
            tight.maxSingleBolusUnits = 2.0f;
            tight.maxHourlyDeliveryUnits = 3.0f;
            tight.maxBasalRateUph = 1.0f;
            ASSERT_EQ(setup.saveSafetyLimits(tight), 0);
        }
        storage.setFailReadKey(StorageKey::THERAPY_CONFIG);

        EventDispatcher disp;
        ::testing::NiceMock<MockPumpDevice> dev;
        FakeClock clock{1700000000};
        TestablePumpService svc(disp, dev, storage, clock);
        allowAudioCalls(dev);
        svc.init();
        ASSERT_TRUE(svc.getSafetySupervisor().hasFault(FaultLockoutFlags::STORAGE));

        // Act: reset while read still fails -> remains locked
        disp.dispatch(StorageFaultReset{});
        svc.flushCommands();
        EXPECT_TRUE(svc.getSafetySupervisor().hasFault(FaultLockoutFlags::STORAGE));

        // Act: read error clears, reset again -> original tight limits preserved, therapy not stopped
        storage.clearFailReadKey();
        disp.dispatch(StorageFaultReset{});
        svc.flushCommands();

        // Assert
        EXPECT_FALSE(svc.getSafetySupervisor().hasFault(FaultLockoutFlags::STORAGE));
        EXPECT_FLOAT_EQ(svc.getSafetySupervisor().getLimits().maxSingleBolusUnits, 2.0f);
        EXPECT_FALSE(svc.getSafetySupervisor().isTherapyStopped());
    }

    // Case 3: pre-recovery HMI basal edit at stale revision is rejected after temporary read or init error clears
    for (const bool failInit : {false, true})
    {
        InMemoryStorage storage;
        storeUtcTimeZone(storage);
        {
            DeliveryLedger setup(storage);
            ASSERT_EQ(setup.init(), 0);
            BasalProfile profile{};
            profile.segmentCount = 1U;
            profile.segments[0] = BasalSegment{0U, 1.0f};
            ASSERT_EQ(setup.saveBasalProfile(profile), 0);
        }
        if (failInit)
        {
            storage.setFailInit(true);
        }
        else
        {
            storage.setFailReadKey(StorageKey::THERAPY_CONFIG, -EIO);
        }

        EventDispatcher disp;
        ::testing::NiceMock<MockPumpDevice> dev;
        FakeClock clock{1700000000};
        TestablePumpService svc(disp, dev, storage, clock);
        allowAudioCalls(dev);
        PumpTherapySnapshot lastSnap{};
        disp.subscribe<PumpTherapySnapshot>([&lastSnap](const PumpTherapySnapshot &snap) { lastSnap = snap; });
        std::vector<RequestAnswer> answers;
        disp.subscribe<RequestAnswer>([&answers](const RequestAnswer &answer) { answers.push_back(answer); });

        svc.init();
        ASSERT_TRUE(svc.getSafetySupervisor().hasFault(FaultLockoutFlags::STORAGE));
        const uint32_t preRecoveryRevision = lastSnap.basalTemplateRevision;
        EXPECT_GT(preRecoveryRevision, 0U);

        // Act: clear storage error, recover stored 1.0 U/h profile, then submit stale HMI draft from pre-recovery
        // revision
        storage.setFailInit(false);
        storage.clearFailReadKey();
        disp.dispatch(StorageFaultReset{});
        svc.flushCommands();
        ASSERT_FALSE(svc.getSafetySupervisor().hasFault(FaultLockoutFlags::STORAGE));
        EXPECT_GT(lastSnap.basalTemplateRevision, preRecoveryRevision);

        BasalProfile staleDraft{};
        staleDraft.segmentCount = 1U;
        staleDraft.segments[0] = BasalSegment{0U, 0.25f};
        answers.clear();
        disp.dispatch(
            BasalProfileUpdate{staleDraft, RequestId{RequestSource::PUMP_SCREEN, 7U}, 1U, preRecoveryRevision});
        svc.flushCommands();

        // Assert: stale edit rejected and stored 1.0 U/h profile remains unchanged
        ASSERT_EQ(answers.size(), 1U);
        EXPECT_FALSE(answers[0].accepted);
        EXPECT_EQ(answers[0].reason, SafetyRejectReason::STALE_REQUEST);
        DeliveryLedger check(storage);
        ASSERT_EQ(check.init(), 0);
        EXPECT_FLOAT_EQ(check.getBasalProfile().segments[0].rateUph, 1.0f);
    }
}

TEST_F(PumpServiceTest, StorageFaultReset_Should_MergeRecoveredFaultOnPartialFailureAndEmitAnnunciation)
{
    // Arrange: OCCLUSION persisted in flash, then FAULTS fails to read at boot
    InMemoryStorage storage;
    storeUtcTimeZone(storage);
    {
        DeliveryLedger setup(storage);
        ASSERT_EQ(setup.init(), 0);
        ASSERT_EQ(setup.saveLatchedFaults(FaultLockoutFlags::OCCLUSION), 0);
    }
    storage.setFailReadKey(StorageKey::FAULTS);

    EventDispatcher disp;
    ::testing::NiceMock<MockPumpDevice> dev;
    FakeClock clock{1700000000};
    TestablePumpService svc(disp, dev, storage, clock);
    allowAudioCalls(dev);

    bool sawOcclusionAnnunciation = false;
    disp.subscribe<PumpAnnunciationStatus>([&](const PumpAnnunciationStatus &evt) {
        if (evt.annunciation == AnnunciationType::OCCLUSION_DETECTED && !evt.cancel)
        {
            sawOcclusionAnnunciation = true;
        }
    });

    svc.init();
    ASSERT_TRUE(svc.getSafetySupervisor().hasFault(FaultLockoutFlags::STORAGE));
    ASSERT_FALSE(svc.getSafetySupervisor().hasFault(FaultLockoutFlags::OCCLUSION));

    // Act 1: restore reads, but fail the first write during reset (PLUNGER) so reset partially fails after recovering
    // FAULTS
    storage.clearFailReadKey();
    storage.setFailNextWrite(true);
    disp.dispatch(StorageFaultReset{});
    svc.flushCommands();

    // Assert 1: STORAGE stays latched, OCCLUSION is merged into SafetySupervisor, and OCCLUSION_DETECTED was emitted
    EXPECT_TRUE(svc.getSafetySupervisor().hasFault(FaultLockoutFlags::STORAGE));
    EXPECT_TRUE(svc.getSafetySupervisor().hasFault(FaultLockoutFlags::OCCLUSION));
    EXPECT_TRUE(sawOcclusionAnnunciation);

    // Act 2: a HARDWARE fault arrives before retrying reset -> must NOT overwrite OCCLUSION in flash
    disp.dispatch(PumpFaultEvent{AnnunciationType::MECHANICAL_ISSUE});
    svc.flushCommands();
    disp.dispatch(StorageFaultReset{});
    svc.flushCommands();

    // Assert 2: both OCCLUSION and HARDWARE are preserved in SafetySupervisor and flash
    const uint8_t expected = static_cast<uint8_t>(FaultLockoutFlags::OCCLUSION | FaultLockoutFlags::HARDWARE);
    EXPECT_FALSE(svc.getSafetySupervisor().hasFault(FaultLockoutFlags::STORAGE));
    EXPECT_EQ(svc.getSafetySupervisor().getFaultLockoutMask() & FaultLockoutFlags::PERSISTED_MASK, expected);

    DeliveryLedger rebooted(storage);
    ASSERT_EQ(rebooted.init(), 0);
    EXPECT_EQ(rebooted.getLatchedFaults(), expected);
}

TEST_F(PumpServiceTest, init_Should_LogTbrEndedErrorAbort_When_RebootedDuringActiveTbr)
{
    // Arrange: persisted history ends with an unclosed TBR_STARTED
    InMemoryStorage storage;
    {
        DeliveryLedger writer(storage);
        ASSERT_EQ(writer.init(), 0);
        ASSERT_EQ(writer.appendLog(LedgerEventType::TBR_STARTED, 1.2f, 30U, 1700000000, history_detail::pack(800U)), 0);
    }

    EventDispatcher disp;
    ::testing::NiceMock<MockPumpDevice> dev;
    FakeClock clock{1700000600};
    TestablePumpService svc(disp, dev, storage, clock);
    allowAudioCalls(dev);

    // Act
    svc.init();

    // Assert: TBR_ENDED with ERROR_ABORT was logged once
    DeliveryLedger check1(storage);
    ASSERT_EQ(check1.init(), 0);
    EXPECT_FALSE(check1.latestUnclosedTbr().has_value());
    LedgerLogEntry last{};
    ASSERT_TRUE(check1.getLogEntry(check1.getLogCount() - 1U, last));
    EXPECT_EQ(last.type, LedgerEventType::TBR_ENDED);
    EXPECT_EQ(last.code, TbrEndCode::ERROR_ABORT);
    EXPECT_FLOAT_EQ(last.units, 1.2f);
    const size_t countAfterFirstBoot = check1.getLogCount();

    // Act 2: second boot must not duplicate TBR_ENDED
    EventDispatcher disp2;
    ::testing::NiceMock<MockPumpDevice> dev2;
    TestablePumpService svc2(disp2, dev2, storage, clock);
    allowAudioCalls(dev2);
    svc2.init();

    DeliveryLedger check2(storage);
    ASSERT_EQ(check2.init(), 0);
    EXPECT_EQ(check2.getLogCount(), countAfterFirstBoot);
}

TEST_F(PumpServiceTest, storageFaultReset_Should_CloseOrphanedTbrExactlyOnceAcrossResetAndReboot)
{
    // Arrange: persisted history has an open TBR, and LIMITS read fails at boot
    InMemoryStorage storage;
    {
        DeliveryLedger writer(storage);
        ASSERT_EQ(writer.init(), 0);
        ASSERT_EQ(writer.appendLog(LedgerEventType::TBR_STARTED, 1.5f, 30U, 1700000000, history_detail::pack(900U)), 0);
    }
    storage.setFailReadKey(StorageKey::THERAPY_CONFIG, -EIO);

    EventDispatcher disp;
    ::testing::NiceMock<MockPumpDevice> dev;
    FakeClock clock{1700000600};
    TestablePumpService svc(disp, dev, storage, clock);
    allowAudioCalls(dev);
    svc.init();
    ASSERT_TRUE(svc.getSafetySupervisor().hasFault(FaultLockoutFlags::STORAGE));

    // Act: restore reads and dispatch StorageFaultReset
    storage.clearFailReadKey();
    disp.dispatch(StorageFaultReset{});
    svc.flushCommands();

    // Assert: lockout cleared, orphaned TBR closed with exactly one ERROR_ABORT
    EXPECT_FALSE(svc.getSafetySupervisor().hasFault(FaultLockoutFlags::STORAGE));
    DeliveryLedger check1(storage);
    ASSERT_EQ(check1.init(), 0);
    EXPECT_FALSE(check1.latestUnclosedTbr().has_value());
    size_t errorAborts = 0U;
    for (size_t i = 0U; i < check1.getLogCount(); ++i)
    {
        LedgerLogEntry e{};
        ASSERT_TRUE(check1.getLogEntry(i, e));
        if (e.type == LedgerEventType::TBR_ENDED && e.code == TbrEndCode::ERROR_ABORT)
        {
            ++errorAborts;
        }
    }
    EXPECT_EQ(errorAborts, 1U);

    // Reboot must not log a second ERROR_ABORT
    EventDispatcher disp2;
    ::testing::NiceMock<MockPumpDevice> dev2;
    TestablePumpService svc2(disp2, dev2, storage, clock);
    allowAudioCalls(dev2);
    svc2.init();

    DeliveryLedger check2(storage);
    ASSERT_EQ(check2.init(), 0);
    errorAborts = 0U;
    for (size_t i = 0U; i < check2.getLogCount(); ++i)
    {
        LedgerLogEntry e{};
        ASSERT_TRUE(check2.getLogEntry(i, e));
        if (e.type == LedgerEventType::TBR_ENDED && e.code == TbrEndCode::ERROR_ABORT)
        {
            ++errorAborts;
        }
    }
    EXPECT_EQ(errorAborts, 1U);
}

TEST_F(PumpServiceTest, faultRaiseAndClear_Should_LogMatchingInstanceIdWithPendingThenConfirmed)
{
    // Arrange: set a non-zero IDS base and raise two faults so their assigned IDs are distinct and match live IDS
    constexpr uint16_t FIRST_ID = 0x1234U;
    mDispatcher.dispatch(AnnunciationIdBaseUpdated{FIRST_ID});
    EXPECT_CALL(mMockDevice, onStopBolusRequest()).Times(2);
    mService.emitHardwareFault(AnnunciationType::OCCLUSION_DETECTED);
    mService.emitHardwareFault(AnnunciationType::MECHANICAL_ISSUE);
    mService.flushCommands();

    // Act: clear the second fault
    mDispatcher.dispatch(ClearHardwareFault{});
    mService.flushCommands();

    // Assert: both raises have distinct IDs based on FIRST_ID, and clear matches MECHANICAL_ISSUE with CONFIRMED
    const DeliveryLedger &ledger = mService.getDeliveryLedger();
    std::optional<LedgerLogEntry> occlusionRaise;
    std::optional<LedgerLogEntry> mechRaise;
    std::optional<LedgerLogEntry> mechClear;
    for (size_t i = 0U; i < ledger.getLogCount(); ++i)
    {
        LedgerLogEntry e{};
        ASSERT_TRUE(ledger.getLogEntry(i, e));
        if (e.type == LedgerEventType::FAULT && e.code == static_cast<uint16_t>(AnnunciationType::OCCLUSION_DETECTED))
        {
            occlusionRaise = e;
        }
        else if (e.type == LedgerEventType::FAULT &&
                 e.code == static_cast<uint16_t>(AnnunciationType::MECHANICAL_ISSUE))
        {
            if (history_detail::high(e.detail) == AnnunciationEventState::PENDING)
            {
                mechRaise = e;
            }
            else if (history_detail::high(e.detail) == AnnunciationEventState::CONFIRMED)
            {
                mechClear = e;
            }
        }
    }
    ASSERT_TRUE(occlusionRaise.has_value());
    ASSERT_TRUE(mechRaise.has_value());
    ASSERT_TRUE(mechClear.has_value());
    EXPECT_EQ(history_detail::low(occlusionRaise->detail), FIRST_ID);
    EXPECT_EQ(history_detail::low(mechRaise->detail), static_cast<uint16_t>(FIRST_ID + 1U));
    EXPECT_EQ(history_detail::low(mechClear->detail), history_detail::low(mechRaise->detail));
}

TEST_F(PumpServiceTest, usbAttachWhileIdle_Should_LogInternalAuditNotExportablePendingAlarm)
{
    // Arrange
    const size_t beforeCount = mService.getDeliveryLedger().getLogCount();

    // Act: attach USB while pump is idle
    mDispatcher.dispatch(UsbConnectionStateChanged{true});
    mService.flushCommands();

    // Assert: internal audit entry is recorded (omitted from IDS export), never a PENDING SYSTEM_ISSUE
    const DeliveryLedger &ledger = mService.getDeliveryLedger();
    ASSERT_GT(ledger.getLogCount(), beforeCount);
    LedgerLogEntry entry{};
    ASSERT_TRUE(ledger.getLogEntry(ledger.getLogCount() - 1U, entry));
    EXPECT_EQ(entry.type, LedgerEventType::ALARM);
    EXPECT_EQ(entry.code, static_cast<uint16_t>(AnnunciationType::SYSTEM_ISSUE));
    EXPECT_EQ(history_detail::high(entry.detail), AnnunciationEventState::AUDIT);
}

TEST_F(PumpServiceTest, restoredFaultBeforeIdBase_Should_LogMatchingRaiseAndClearIdsAfterBaseArrives)
{
    // Arrange: persist HARDWARE fault and initialize PumpService BEFORE dispatching non-zero base
    InMemoryStorage storage;
    {
        DeliveryLedger writer(storage);
        ASSERT_EQ(writer.init(), 0);
        ASSERT_EQ(writer.saveLatchedFaults(FaultLockoutFlags::HARDWARE), 0);
    }

    EventDispatcher disp;
    ::testing::NiceMock<MockPumpDevice> dev;
    FakeClock clock{1700000600};
    TestablePumpService svc(disp, dev, storage, clock);
    allowAudioCalls(dev);
    svc.init();
    ASSERT_TRUE(svc.getSafetySupervisor().hasFault(FaultLockoutFlags::HARDWARE));

    // Act: dispatch non-zero base (like controlService.init() after pumpService.init()), then clear fault
    constexpr uint16_t FIRST_ID = 0x1234U;
    disp.dispatch(AnnunciationIdBaseUpdated{FIRST_ID});
    disp.dispatch(ClearHardwareFault{});
    svc.flushCommands();

    // Assert: both PENDING raise and CONFIRMED clear use FIRST_ID (0x1234)
    const DeliveryLedger &ledger = svc.getDeliveryLedger();
    std::optional<LedgerLogEntry> raiseEntry;
    std::optional<LedgerLogEntry> clearEntry;
    for (size_t i = 0U; i < ledger.getLogCount(); ++i)
    {
        LedgerLogEntry e{};
        ASSERT_TRUE(ledger.getLogEntry(i, e));
        if (e.type == LedgerEventType::FAULT && e.code == static_cast<uint16_t>(AnnunciationType::MECHANICAL_ISSUE))
        {
            if (history_detail::high(e.detail) == AnnunciationEventState::PENDING)
            {
                raiseEntry = e;
            }
            else if (history_detail::high(e.detail) == AnnunciationEventState::CONFIRMED)
            {
                clearEntry = e;
            }
        }
    }
    ASSERT_TRUE(raiseEntry.has_value());
    ASSERT_TRUE(clearEntry.has_value());
    EXPECT_EQ(history_detail::low(raiseEntry->detail), FIRST_ID);
    EXPECT_EQ(history_detail::low(clearEntry->detail), FIRST_ID);
}

TEST_F(PumpServiceTest, pumpStatusUpdate_Should_ClearResolvedAlarmsBeforeRaisingNewWarnings_When_TableIsFull)
{
    // Arrange: fill all 8 annunciation slots
    PumpTherapySnapshot latest{};
    mDispatcher.subscribe<PumpTherapySnapshot>([&latest](const PumpTherapySnapshot &snap) { latest = snap; });
    for (const AnnunciationType type :
         {AnnunciationType::PRIMING_ISSUE, AnnunciationType::BATTERY_LOW, AnnunciationType::DATE_TIME_ISSUE,
          AnnunciationType::MAX_DELIVERY, AnnunciationType::RESERVOIR_LOW, AnnunciationType::SYSTEM_ISSUE,
          AnnunciationType::OCCLUSION_DETECTED, AnnunciationType::MECHANICAL_ISSUE})
    {
        mDispatcher.dispatch(PumpAnnunciationStatus{type, false});
    }
    ASSERT_EQ(latest.annunciations.activeAnnunciationCount, ActiveAnnunciations::MAX_ACTIVE_ANNUNCIATIONS);

    // Act: one PumpStatus both clears PRIMING_ISSUE and raises MAGNETIC_INTERFERENCE
    PumpStatus status{};
    status.reservoirAttached = true;
    status.primed = true;
    status.magneticAnomaly = true;
    mService.emitStatus(status);

    // Assert: PRIMING_ISSUE cleared, MAGNETIC_INTERFERENCE raised, and unrelated BATTERY_LOW preserved
    EXPECT_FALSE(latest.annunciations.hasAnnunciation(AnnunciationType::PRIMING_ISSUE));
    EXPECT_TRUE(latest.annunciations.hasAnnunciation(AnnunciationType::MAGNETIC_INTERFERENCE));
    EXPECT_TRUE(latest.annunciations.hasAnnunciation(AnnunciationType::BATTERY_LOW));
}
