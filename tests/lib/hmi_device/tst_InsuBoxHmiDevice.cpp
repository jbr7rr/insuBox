#include <cstring>
#include <gtest/gtest.h>
#include <hmi/insubox/InsuBoxHmiDevice.h>
#include <lvgl.h>
#include <string>
#include <zephyr/input/input.h>
#include <zephyr/kernel.h>

namespace
{
    K_THREAD_STACK_DEFINE(sQueueStack, 32768);

    class FakeHmiCallback : public IHmiCallback
    {
    public:
        int stops{0};
        int calibrates{0};
        int therapyStops{0};
        int therapyResumes{0};
        int refused{0};
        int clockJumpAcks{0};
        int alarmAcks{0};
        int basalTemplateReads{0};
        uint8_t lastReadTemplate{0U};
        int basalTemplateActivates{0};
        uint8_t lastActivatedTemplate{0U};
        uint32_t lastActivatedRevision{0U};
        int basalTemplateResets{0};
        uint8_t lastResetTemplate{0U};
        uint32_t lastResetRevision{0U};
        int basalProfileUpdates{0};
        uint8_t lastSavedTemplate{0U};
        uint32_t lastSavedRevision{0U};
        int retracts{0};
        int flightModeRequests{0};
        bool lastFlightModeEnable{false};

        void stopBolusRequest() override
        {
            ++stops;
        }
        void refusePhoneTimeZoneRequest() override
        {
            ++refused;
        }
        void userBtPairingResponse(struct bt_conn *, bool) override {}
        void btPairingModeRequest(bool) override {}
        void setFlightModeRequest(bool enable) override
        {
            ++flightModeRequests;
            lastFlightModeEnable = enable;
        }
        void bolusRequest(float, time_t) override {}
        void retractRequest() override
        {
            ++retracts;
        }
        void primeRequest() override {}
        void calibrateRequest() override
        {
            ++calibrates;
        }
        void tempBasalRequest(float, uint16_t, time_t) override {}
        void cancelTempBasalRequest() override {}
        void stopTherapyRequest() override
        {
            ++therapyStops;
        }
        void resumeTherapyRequest() override
        {
            ++therapyResumes;
        }
        void basalProfileUpdateRequest(const BasalProfile &, uint8_t templateNumber, uint32_t expectedRevision) override
        {
            ++basalProfileUpdates;
            lastSavedTemplate = templateNumber;
            lastSavedRevision = expectedRevision;
        }
        void basalTemplateReadRequest(uint8_t templateNumber) override
        {
            ++basalTemplateReads;
            lastReadTemplate = templateNumber;
        }
        void basalTemplateActivateRequest(uint8_t templateNumber, uint32_t expectedRevision) override
        {
            ++basalTemplateActivates;
            lastActivatedTemplate = templateNumber;
            lastActivatedRevision = expectedRevision;
        }
        void basalTemplateResetRequest(uint8_t templateNumber, uint32_t expectedRevision) override
        {
            ++basalTemplateResets;
            lastResetTemplate = templateNumber;
            lastResetRevision = expectedRevision;
        }
        void safetyLimitsUpdateRequest(const SafetyLimits &) override {}
        void enterUpdateModeRequest() override {}
        void setDateTimeRequest(time_t) override {}
        void setTimeZoneRequest(const TimeZoneSetting &) override {}
        void setConfirmPhoneTimeZoneRequest(bool) override {}
        void setHmiChimesMuted(bool) override {}
        void setDisplayTimeoutSec(uint16_t) override {}
        void clockJumpAcknowledgeRequest() override
        {
            ++clockJumpAcks;
        }
        void storageFaultResetRequest() override {}
        void clearOcclusionFaultRequest() override {}
        void clearHardwareFaultRequest() override {}
        void clearMagneticFaultRequest() override {}
        void acknowledgeAlarm(AnnunciationType) override
        {
            ++alarmAcks;
        }
        void playChime(AudioTone) override {}
    };

    class TestableHmiDevice : public InsuBoxHmiDevice
    {
    public:
        using InsuBoxHmiDevice::init;
        using InsuBoxHmiDevice::InsuBoxHmiDevice;
        using InsuBoxHmiDevice::isDisplayOn;
        using InsuBoxHmiDevice::isKeylocked;
        using InsuBoxHmiDevice::onBasalTemplateView;
        using InsuBoxHmiDevice::onStateUpdated;
        using InsuBoxHmiDevice::setDisplayPower;
        using InsuBoxHmiDevice::showMainScreen;
    };

    bool isShown(lv_obj_t *obj, const char *text)
    {
        if (lv_obj_check_type(obj, &lv_label_class) && std::strstr(lv_label_get_text(obj), text) != nullptr)
        {
            return lv_obj_is_visible(obj);
        }
        for (uint32_t i = 0U; i < lv_obj_get_child_count(obj); ++i)
        {
            if (isShown(lv_obj_get_child(obj, static_cast<int32_t>(i)), text))
            {
                return true;
            }
        }
        return false;
    }

    int32_t findLabelParentY(lv_obj_t *obj, const char *text)
    {
        if (lv_obj_check_type(obj, &lv_label_class) && std::strstr(lv_label_get_text(obj), text) != nullptr &&
            lv_obj_is_visible(obj))
        {
            lv_obj_t *parent = lv_obj_get_parent(obj);
            return (parent != nullptr) ? lv_obj_get_y(parent) : -1;
        }
        for (uint32_t i = 0U; i < lv_obj_get_child_count(obj); ++i)
        {
            const int32_t y = findLabelParentY(lv_obj_get_child(obj, static_cast<int32_t>(i)), text);
            if (y >= 0)
            {
                return y;
            }
        }
        return -1;
    }

    /// The real screen device on a dummy display. LVGL only runs on the queue, as in the firmware.
    class InsuBoxHmiDeviceTest : public ::testing::Test
    {
    protected:
        static k_work_q sQueue;
        static FakeHmiCallback sCallback;
        static TestableHmiDevice *sDevice;
        static uint32_t sZoneChanges;
        static uint32_t sProfileChanges;
        static uint32_t sCalibrationOutcomes;
        HmiState mState{};

        static void SetUpTestSuite()
        {
            k_work_queue_init(&sQueue);
            k_work_queue_start(&sQueue, sQueueStack, K_THREAD_STACK_SIZEOF(sQueueStack), 5, nullptr);
            static TestableHmiDevice device(sCallback, sQueue);
            sDevice = &device;
            onQueue([]() { sDevice->init(); });
        }

        void SetUp() override
        {
            sCallback.stops = 0;
            sCallback.refused = 0;
            sCallback.clockJumpAcks = 0;
            sCallback.alarmAcks = 0;
            mState.hasPumpState = true;
            mState.pump.timeZone.source = TimeZoneSource::OTHER;
            mState.pump.phoneZoneChanges = sZoneChanges;
            mState.pump.phoneProfileChanges = sProfileChanges;
            mState.calibrationOutcomeSequence = sCalibrationOutcomes;
            update();
        }

        template <typename Function> static void onQueue(Function function)
        {
            struct Job
            {
                k_work work;
                Function *function;
            } job{};
            job.function = &function;
            k_work_init(&job.work, [](k_work *work) { (*CONTAINER_OF(work, Job, work)->function)(); });
            (void)k_work_submit_to_queue(&sQueue, &job.work);
            k_work_sync sync{};
            (void)k_work_flush(&job.work, &sync);
        }

        void update()
        {
            onQueue([this]() { sDevice->onStateUpdated(mState); });
            k_msleep(100);
        }

        void press(uint16_t key)
        {
            (void)input_report_key(nullptr, key, 1, true, K_FOREVER);
            k_msleep(100);
            (void)input_report_key(nullptr, key, 0, true, K_FOREVER);
            k_msleep(100);
        }

        static bool shows(const char *text)
        {
            bool found = false;
            onQueue([&found, text]() { found = isShown(lv_screen_active(), text); });
            return found;
        }

        static int32_t lockOverlayY()
        {
            int32_t y = -1;
            onQueue([&y]() { y = findLabelParentY(lv_screen_active(), "LOCK"); });
            return y;
        }

        static bool displayOn()
        {
            bool on = false;
            onQueue([&on]() { on = sDevice->isDisplayOn(); });
            return on;
        }

        void changeZoneFromPhone()
        {
            mState.pump.phoneZoneChanges = ++sZoneChanges;
        }

        void openStopDialog()
        {
            mState.pump.activeMode = PumpActiveMode::DELIVERING_BOLUS;
            mState.hasBolusProgress = true;
            mState.bolusProgress.kind = DeliveryKind::BOLUS;
            mState.bolusProgress.requestedAmount = 2.0f;
            mState.bolusProgress.deliveredAmount = 0.5f;
            update();
            press(INPUT_KEY_ENTER);
            ASSERT_TRUE(shows("Stop Bolus?"));
        }

        void finishDelivery()
        {
            mState.pump.activeMode = PumpActiveMode::IDLE;
            mState.hasBolusProgress = false;
            update();
        }
    };

    k_work_q InsuBoxHmiDeviceTest::sQueue{};
    FakeHmiCallback InsuBoxHmiDeviceTest::sCallback{};
    TestableHmiDevice *InsuBoxHmiDeviceTest::sDevice{nullptr};
    uint32_t InsuBoxHmiDeviceTest::sZoneChanges{0U};
    uint32_t InsuBoxHmiDeviceTest::sProfileChanges{0U};
    uint32_t InsuBoxHmiDeviceTest::sCalibrationOutcomes{0U};
} // namespace

TEST_F(InsuBoxHmiDeviceTest, stopDialog_Should_StayInCharge_When_ThePhoneChangesTheZone)
{
    // Arrange
    openStopDialog();

    // Act
    changeZoneFromPhone();
    update();
    ASSERT_TRUE(shows("Stop Bolus?"));
    press(INPUT_KEY_ENTER);

    // Assert
    EXPECT_EQ(sCallback.stops, 1);
    EXPECT_FALSE(shows("Time changed"));

    // Act
    finishDelivery();

    // Assert: the notice was kept for later
    EXPECT_TRUE(shows("Time changed"));
    press(INPUT_KEY_ENTER);
    EXPECT_FALSE(shows("Time changed"));
}

TEST_F(InsuBoxHmiDeviceTest, phoneZoneQuestion_Should_WaitUntilTheDeliveryIsDone)
{
    // Arrange
    mState.pump.activeMode = PumpActiveMode::DELIVERING_BOLUS;
    mState.pump.waitingPhoneZone = PhoneTimeZone{540, 0};

    // Act and assert
    update();
    EXPECT_FALSE(shows("New time zone?"));
    finishDelivery();
    EXPECT_TRUE(shows("New time zone?"));

    // Act and assert: a delivery takes the screen back
    mState.pump.activeMode = PumpActiveMode::PRIMING;
    update();
    EXPECT_FALSE(shows("New time zone?"));
    press(INPUT_KEY_ENTER);
    EXPECT_EQ(sCallback.stops, 1);

    mState.pump.waitingPhoneZone.reset();
    finishDelivery();
}

TEST_F(InsuBoxHmiDeviceTest, phoneZoneQuestion_Should_ShowTheLatestZone)
{
    // Arrange
    mState.pump.waitingPhoneZone = PhoneTimeZone{540, 0};
    update();
    ASSERT_TRUE(shows("Phone is on UTC+9"));

    // Act and assert: the open question
    mState.pump.waitingPhoneZone = PhoneTimeZone{-300, 0};
    update();
    EXPECT_TRUE(shows("Phone is on UTC-5"));
    EXPECT_FALSE(shows("UTC+9"));

    // Act and assert: the page to choose the place goes back to the question
    press(INPUT_KEY_ENTER);
    ASSERT_TRUE(shows("Phone's zone: UTC-5"));
    mState.pump.waitingPhoneZone = PhoneTimeZone{540, 0};
    update();
    EXPECT_TRUE(shows("Phone is on UTC+9"));

    // Act and assert
    press(INPUT_KEY_DOWN);
    press(INPUT_KEY_ENTER);
    EXPECT_EQ(sCallback.refused, 1);
    mState.pump.waitingPhoneZone.reset();
    update();
}

TEST_F(InsuBoxHmiDeviceTest, menu_Should_ShowRecoveryImmediately_When_ClockJumpArrivesWhileMenuIsOpen)
{
    // Arrange — open Menu with a valid time zone and no active alerts (MainScreen focuses Menu when not ready)
    mState.pump.primed = false;
    mState.pump.deliveryReady = false;
    update();
    press(INPUT_KEY_ENTER);
    ASSERT_TRUE(shows("Therapy"));
    ASSERT_FALSE(shows("Alerts & Recovery"));

    // Act 1 — latch a clock jump and raise DATE_TIME_ISSUE while Menu is already open
    mState.pump.clockJumpLatched = true;
    mState.pump.annunciations.updateAnnunciation(AnnunciationType::DATE_TIME_ISSUE, false);
    update();

    // Assert 1 — Check Clock overlay is on top and directs to Menu > Alerts
    ASSERT_TRUE(shows("Check Clock"));
    EXPECT_TRUE(shows("Menu > Alerts"));

    // Act 2 — acknowledge Check Clock; recovery row must immediately be visible and focused in Menu
    press(INPUT_KEY_ENTER);
    EXPECT_EQ(sCallback.alarmAcks, 1);
    ASSERT_TRUE(shows("Alerts & Recovery (!)"));

    // Act 3 — open Alerts & Recovery and select Acknowledge Clock Jump without leaving Menu
    press(INPUT_KEY_ENTER);
    ASSERT_TRUE(shows("Acknowledge Clock Jump"));
    press(INPUT_KEY_ENTER);

    // Assert 3 — clock jump recovery request was dispatched
    EXPECT_EQ(sCallback.clockJumpAcks, 1);
}

TEST_F(InsuBoxHmiDeviceTest, therapyMenu_Should_StopAndResume_When_EnterIsHeld)
{
    // Arrange
    const auto hold = []() {
        (void)input_report_key(nullptr, INPUT_KEY_ENTER, 1, true, K_FOREVER);
        k_msleep(4000);
        (void)input_report_key(nullptr, INPUT_KEY_ENTER, 0, true, K_FOREVER);
        k_msleep(200);
    };
    const auto openTherapyMenu = [this]() {
        press(INPUT_KEY_DOWN);
        press(INPUT_KEY_ENTER);
        ASSERT_TRUE(shows("Therapy"));
        press(INPUT_KEY_ENTER);
    };
    mState.pump.deliveryReady = false; // Only the menu can be chosen
    update();

    // Act: a short press is not enough
    openTherapyMenu();
    for (int i = 0; i < 6 && !shows("Stop Therapy"); ++i)
    {
        press(INPUT_KEY_DOWN);
    }
    ASSERT_TRUE(shows("Stop Therapy"));
    press(INPUT_KEY_ENTER);
    ASSERT_TRUE(shows("No insulin until you resume"));
    press(INPUT_KEY_ENTER);
    EXPECT_EQ(sCallback.therapyStops, 0);
    hold();

    // Assert
    EXPECT_EQ(sCallback.therapyStops, 1);

    // Act
    mState.pump.therapyStopped = true;
    update();
    openTherapyMenu();
    ASSERT_TRUE(shows("Resume Therapy"));
    press(INPUT_KEY_ENTER);
    ASSERT_TRUE(shows("Insulin starts again"));
    hold();

    // Assert
    EXPECT_EQ(sCallback.therapyResumes, 1);
    EXPECT_EQ(sCallback.therapyStops, 1);
}

TEST_F(InsuBoxHmiDeviceTest, basalProfileNotice_Should_FollowTheTimeNotice)
{
    // Act: both while a bolus runs
    openStopDialog();
    changeZoneFromPhone();
    mState.pump.phoneProfileChanges = ++sProfileChanges;
    update();
    press(INPUT_KEY_ENTER);
    finishDelivery();

    // Assert
    EXPECT_TRUE(shows("Time changed"));
    press(INPUT_KEY_ENTER);
    EXPECT_TRUE(shows("Basal changed"));
    EXPECT_TRUE(shows("New profile, from phone"));
    press(INPUT_KEY_ENTER);
    EXPECT_FALSE(shows("Basal changed"));
}

TEST_F(InsuBoxHmiDeviceTest, therapyMenu_Should_FollowAStopFromThePhone)
{
    // Arrange
    mState.pump.deliveryReady = false;
    update();
    press(INPUT_KEY_DOWN);
    press(INPUT_KEY_ENTER);
    press(INPUT_KEY_ENTER);
    for (int i = 0; i < 6 && !shows("Stop Therapy"); ++i)
    {
        press(INPUT_KEY_DOWN);
    }
    ASSERT_TRUE(shows("Stop Therapy"));

    // Act
    mState.pump.therapyStopped = true;
    update();

    // Assert: the menu changed with it
    EXPECT_FALSE(shows("Stop Therapy"));
    EXPECT_TRUE(shows("Resume Therapy"));

    // Act: the phone resumes while the pump asks to confirm the resume
    press(INPUT_KEY_ENTER);
    ASSERT_TRUE(shows("Insulin starts again"));
    mState.pump.therapyStopped = false;
    update();

    // Assert
    EXPECT_FALSE(shows("Insulin starts again"));
    EXPECT_TRUE(shows("Therapy"));
}

TEST_F(InsuBoxHmiDeviceTest, keylock_Should_LockOnSleepAndRequireUpDownEnterToUnlock)
{
    // Arrange: unlocked at boot; make sure Menu is reachable
    mState.pump.primed = false;
    mState.pump.deliveryReady = false;
    update();
    bool locked = false;
    onQueue([&locked]() { locked = sDevice->isKeylocked(); });
    ASSERT_FALSE(locked);

    // Act 1: sleep display -> must lock
    onQueue([]() { sDevice->setDisplayPower(false); });
    k_msleep(50);
    onQueue([&locked]() { locked = sDevice->isKeylocked(); });
    EXPECT_TRUE(locked);

    // Act 2: wake press on ENTER only wakes the screen and shows LOCK without opening Menu
    press(INPUT_KEY_ENTER);
    EXPECT_TRUE(shows("LOCK"));
    EXPECT_FALSE(shows("Therapy"));

    // Act 3: stray ENTER press while locked does not open Menu
    press(INPUT_KEY_ENTER);
    EXPECT_TRUE(shows("LOCK"));
    EXPECT_FALSE(shows("Therapy"));

    // Act 4: Up -> Down -> Enter unlocks and does NOT click Menu underneath
    press(INPUT_KEY_UP);
    press(INPUT_KEY_DOWN);
    press(INPUT_KEY_ENTER);
    onQueue([&locked]() { locked = sDevice->isKeylocked(); });

    // Assert: unlocked, LOCK overlay gone, still on MainScreen (Menu not accidentally opened)
    EXPECT_FALSE(locked);
    EXPECT_FALSE(shows("LOCK"));
    EXPECT_FALSE(shows("Therapy"));

    // Act 5: subsequent deliberate ENTER opens Menu normally
    press(INPUT_KEY_ENTER);
    EXPECT_TRUE(shows("Therapy"));
}

TEST_F(InsuBoxHmiDeviceTest, keylock_Should_BlockAlarmAckUntilUnlocked)
{
    // Arrange: sleep display so keypad is locked
    onQueue([]() { sDevice->setDisplayPower(false); });
    k_msleep(50);

    // Act 1: critical alarm arrives while asleep -> wakes screen with alarm AND LOCK overlay
    mState.pump.annunciations.updateAnnunciation(AnnunciationType::OCCLUSION_DETECTED, false);
    update();

    // Assert 1: alarm title and LOCK overlay are both visible
    ASSERT_TRUE(shows("Occlusion"));
    ASSERT_TRUE(shows("LOCK"));

    // Act 2: stray ENTER while locked must NOT acknowledge the alarm
    press(INPUT_KEY_ENTER);
    EXPECT_EQ(sCallback.alarmAcks, 0);
    EXPECT_TRUE(shows("Occlusion"));
    EXPECT_TRUE(shows("LOCK"));

    // Act 3: unlock with Up -> Down -> Enter; alarm remains visible and unacknowledged
    press(INPUT_KEY_UP);
    press(INPUT_KEY_DOWN);
    press(INPUT_KEY_ENTER);
    EXPECT_EQ(sCallback.alarmAcks, 0);
    EXPECT_FALSE(shows("LOCK"));
    EXPECT_TRUE(shows("Occlusion"));

    // Act 4: deliberate ENTER now acknowledges the alarm
    press(INPUT_KEY_ENTER);
    EXPECT_EQ(sCallback.alarmAcks, 1);

    // Cleanup
    mState.pump.annunciations = {};
    update();
}

TEST_F(InsuBoxHmiDeviceTest, keylock_Should_BlockBolusStopUntilUnlocked_When_PhoneStartsBolusWhileAsleep)
{
    // Arrange: sleep display so keypad is locked
    onQueue([]() { sDevice->setDisplayPower(false); });
    k_msleep(50);

    // Act 1: phone starts a bolus while pump is asleep
    mState.pump.activeMode = PumpActiveMode::DELIVERING_BOLUS;
    mState.hasBolusProgress = true;
    mState.bolusProgress.kind = DeliveryKind::BOLUS;
    mState.bolusProgress.requestedAmount = 2.0f;
    mState.bolusProgress.deliveredAmount = 0.25f;
    update();

    // Assert 1: LOCK overlay is visible and stray ENTER cannot open Stop Bolus? or stop delivery
    ASSERT_TRUE(shows("LOCK"));
    press(INPUT_KEY_ENTER);
    EXPECT_FALSE(shows("Stop Bolus?"));
    EXPECT_EQ(sCallback.stops, 0);

    // Act 2: unlock with Up -> Down -> Enter, then press ENTER to open Stop Bolus?
    press(INPUT_KEY_UP);
    press(INPUT_KEY_DOWN);
    press(INPUT_KEY_ENTER);
    EXPECT_FALSE(shows("LOCK"));
    EXPECT_FALSE(shows("Stop Bolus?"));

    press(INPUT_KEY_ENTER);
    ASSERT_TRUE(shows("Stop Bolus?"));
    press(INPUT_KEY_ENTER);

    // Assert 2: bolus stop request dispatched only after deliberate unlock + confirm
    EXPECT_EQ(sCallback.stops, 1);

    // Cleanup
    finishDelivery();
}

TEST_F(InsuBoxHmiDeviceTest, keylock_Should_StayAsleepWhenWakeKeyHeldAcrossTimeouts)
{
    // Arrange: let the display sleep via real inactivity (15 s min timeout; fast in native_sim virtual time)
    mState.displayTimeoutSec = 15U;
    update();
    k_msleep(16000);
    ASSERT_FALSE(displayOn());

    // Act 1: press and hold ENTER to wake, then keep holding past two 8 s locked timeouts
    (void)input_report_key(nullptr, INPUT_KEY_ENTER, 1, true, K_FOREVER);
    k_msleep(100);
    ASSERT_TRUE(displayOn());
    ASSERT_TRUE(shows("LOCK"));

    k_msleep(9000);
    EXPECT_FALSE(displayOn());

    k_msleep(9000);
    EXPECT_FALSE(displayOn());

    // Act 2: an alarm arriving while key is still held must still wake the display
    mState.pump.annunciations.updateAnnunciation(AnnunciationType::OCCLUSION_DETECTED, false);
    update();
    EXPECT_TRUE(displayOn());
    EXPECT_TRUE(shows("Occlusion"));
    mState.pump.annunciations = {};
    update();

    // Let it sleep again while still held, then release and wake with a fresh press
    k_msleep(9000);
    EXPECT_FALSE(displayOn());
    (void)input_report_key(nullptr, INPUT_KEY_ENTER, 0, true, K_FOREVER);
    k_msleep(100);
    EXPECT_FALSE(displayOn());

    press(INPUT_KEY_ENTER);
    EXPECT_TRUE(displayOn());
    EXPECT_TRUE(shows("LOCK"));

    // Cleanup: unlock and restore normal timeout
    press(INPUT_KEY_UP);
    press(INPUT_KEY_DOWN);
    press(INPUT_KEY_ENTER);
    mState.displayTimeoutSec = 60U;
    update();
}

TEST_F(InsuBoxHmiDeviceTest, keylock_Should_RestoreBottomPlacement_When_ModalClosesWhileLocked)
{
    // Arrange: sleep display so keypad is locked on MainScreen (bottom bar at y = 52)
    onQueue([]() { sDevice->setDisplayPower(false); });
    k_msleep(50);
    ASSERT_EQ(lockOverlayY(), 52);

    // Act 1: raise alarm while locked -> moves lock overlay to right column (y = 6)
    mState.pump.annunciations.updateAnnunciation(AnnunciationType::OCCLUSION_DETECTED, false);
    update();
    ASSERT_TRUE(shows("Occlusion"));
    EXPECT_EQ(lockOverlayY(), 6);

    // Act 2: clear alarm via state update while still locked -> must restore bottom bar (y = 52)
    mState.pump.annunciations = {};
    update();
    EXPECT_FALSE(shows("Occlusion"));
    EXPECT_EQ(lockOverlayY(), 52);

    // Act 3: phone time-zone prompt while locked (y = 6), displaced by a phone bolus -> restores y = 52
    mState.pump.waitingPhoneZone = PhoneTimeZone{540, 0};
    update();
    ASSERT_TRUE(shows("New time zone?"));
    EXPECT_EQ(lockOverlayY(), 6);

    mState.pump.activeMode = PumpActiveMode::DELIVERING_BOLUS;
    mState.hasBolusProgress = true;
    mState.bolusProgress.kind = DeliveryKind::BOLUS;
    mState.bolusProgress.requestedAmount = 2.0f;
    mState.bolusProgress.deliveredAmount = 0.25f;
    update();
    EXPECT_FALSE(shows("New time zone?"));
    EXPECT_EQ(lockOverlayY(), 52);

    // Cleanup
    mState.pump.waitingPhoneZone.reset();
    finishDelivery();
    press(INPUT_KEY_UP);
    press(INPUT_KEY_DOWN);
    press(INPUT_KEY_ENTER);
}

TEST_F(InsuBoxHmiDeviceTest, CalibrateSensorMenuGatesOnRetractedAndShowsConfirmAndResults)
{
    // Arrange — plunger not retracted yet
    mState.pump.plungerRetracted = false;
    update();
    const int calBefore = sCallback.calibrates;

    // Open Menu -> Reservoir (2nd menu item after Bolus? Let's navigate to Menu -> Reservoir -> Calibrate Sensor)
    press(INPUT_KEY_DOWN);
    press(INPUT_KEY_ENTER); // Open Menu
    // Menu items: Therapy, Reservoir, ...
    press(INPUT_KEY_DOWN);
    press(INPUT_KEY_ENTER); // Open Reservoir
    // Reservoir items: Retract Plunger (focused), Prime Pump, Calibrate Sensor
    press(INPUT_KEY_DOWN);
    press(INPUT_KEY_DOWN);
    press(INPUT_KEY_ENTER); // Select Calibrate Sensor while NOT retracted

    // Assert — shows Not Retracted notice and does not request calibration
    EXPECT_TRUE(shows("Not Retracted"));
    EXPECT_TRUE(shows("Retract plunger first"));
    EXPECT_EQ(sCallback.calibrates, calBefore);

    // Dismiss notice
    press(INPUT_KEY_ENTER);
    EXPECT_FALSE(shows("Not Retracted"));

    // Act — plunger is now retracted; select Calibrate Sensor again
    mState.pump.plungerRetracted = true;
    update();
    press(INPUT_KEY_ENTER); // Still focused on Calibrate Sensor

    // Assert — HoldConfirmScreen opens with reservoir-removed warning
    EXPECT_TRUE(shows("Calibrate Sensor"));
    EXPECT_TRUE(shows("Remove reservoir first!"));

    // Act — hold Enter for >= 1500 ms to confirm calibration
    (void)input_report_key(nullptr, INPUT_KEY_ENTER, 1, true, K_FOREVER);
    k_msleep(1600);
    (void)input_report_key(nullptr, INPUT_KEY_ENTER, 0, true, K_FOREVER);
    k_msleep(100);

    // Assert — calibrateRequest() was called and MainScreen is active
    EXPECT_EQ(sCallback.calibrates, calBefore + 1);

    // Act — enter CALIBRATING mode and verify Stop works
    const int stopsBefore = sCallback.stops;
    mState.pump.activeMode = PumpActiveMode::CALIBRATING;
    mState.pump.calibrated = false;
    mState.pump.deliveryReady = false;
    mState.hasCalibrationProgress = true;
    mState.calibrationProgress = CalibrationProgressUpdate{50U, false, CalibrationOutcome::NONE};
    update();
    EXPECT_TRUE(shows("Calibrating 50%"));
    EXPECT_TRUE(shows("Stop"));
    press(INPUT_KEY_ENTER); // Stop is primary button
    EXPECT_EQ(sCallback.stops, stopsBefore + 1);

    // Act — show PASSED, FAILED, and ABORTED result overlays
    mState.pump.activeMode = PumpActiveMode::IDLE;
    mState.hasCalibrationProgress = false;
    mState.lastCalibrationOutcome = CalibrationOutcome::ABORTED;
    mState.calibrationOutcomeSequence = ++sCalibrationOutcomes;
    update();
    EXPECT_TRUE(shows("Calibration Stopped"));
    press(INPUT_KEY_ENTER);

    mState.lastCalibrationOutcome = CalibrationOutcome::FAILED;
    mState.calibrationOutcomeSequence = ++sCalibrationOutcomes;
    update();
    EXPECT_TRUE(shows("Calibration Failed"));
    press(INPUT_KEY_ENTER);

    mState.pump.calibrated = true;
    mState.lastCalibrationOutcome = CalibrationOutcome::PASSED_RETRACT_NEEDED;
    mState.calibrationOutcomeSequence = ++sCalibrationOutcomes;
    update();
    EXPECT_TRUE(shows("Calibrated"));
    EXPECT_TRUE(shows("Retract before reservoir"));
    press(INPUT_KEY_ENTER);

    mState.lastCalibrationOutcome = CalibrationOutcome::PASSED;
    mState.calibrationOutcomeSequence = ++sCalibrationOutcomes;
    update();
    EXPECT_TRUE(shows("Calibration OK"));
    press(INPUT_KEY_ENTER);
}

TEST_F(InsuBoxHmiDeviceTest, RetractPlungerMenuRequiresHoldConfirm)
{
    // Arrange
    const int retractsBefore = sCallback.retracts;
    press(INPUT_KEY_DOWN);
    press(INPUT_KEY_ENTER); // Open Menu
    press(INPUT_KEY_DOWN);
    press(INPUT_KEY_ENTER); // Open Reservoir (Retract Plunger is focused)

    // Act — select Retract Plunger (must open hold-confirm, not retract immediately)
    press(INPUT_KEY_ENTER);

    // Assert — hold-confirm dialog shown and retract not yet requested
    EXPECT_TRUE(shows("Retract Plunger"));
    EXPECT_TRUE(shows("Disconnect infusion set!"));
    EXPECT_EQ(sCallback.retracts, retractsBefore);

    // Act — cancel back to Reservoir menu
    press(INPUT_KEY_DOWN);
    press(INPUT_KEY_ENTER);
    EXPECT_TRUE(shows("Prime Pump"));
    EXPECT_EQ(sCallback.retracts, retractsBefore);

    // Act — re-open Retract Plunger and hold Enter for >= 1500 ms
    press(INPUT_KEY_ENTER);
    EXPECT_TRUE(shows("Disconnect infusion set!"));
    (void)input_report_key(nullptr, INPUT_KEY_ENTER, 1, true, K_FOREVER);
    k_msleep(1600);
    (void)input_report_key(nullptr, INPUT_KEY_ENTER, 0, true, K_FOREVER);
    k_msleep(100);

    // Assert — retractRequest() called once
    EXPECT_EQ(sCallback.retracts, retractsBefore + 1);
}

TEST_F(InsuBoxHmiDeviceTest, basalEditor_Should_StayClosedUntilValidTemplateAndRevisionLoad)
{
    // Arrange: open Therapy menu with no pump state available
    const int readsBefore = sCallback.basalTemplateReads;
    mState.hasPumpState = false;
    mState.pump.activeBasalTemplate = 2U;
    mState.pump.configuredBasalTemplates = 0x03U;
    update();
    press(INPUT_KEY_DOWN);  // Focus Menu button on MainScreen
    press(INPUT_KEY_ENTER); // Open Menu (focuses Therapy)
    ASSERT_TRUE(shows("Therapy"));
    press(INPUT_KEY_ENTER); // Open Therapy menu
    ASSERT_TRUE(shows("Basal Schedule"));

    // Act 1: selecting Basal Schedule without pump state must neither open profiles nor request a read
    press(INPUT_KEY_DOWN); // Focus Basal Schedule
    press(INPUT_KEY_ENTER);
    EXPECT_EQ(sCallback.basalTemplateReads, readsBefore);
    EXPECT_TRUE(shows("Basal Schedule"));

    // Act 2: enable pump state, open Basal Profiles -> Profile 2 (Active) goes straight to read/edit; reject rev 0
    mState.hasPumpState = true;
    mState.pump.activeBasalTemplate = 2U;
    mState.pump.configuredBasalTemplates = 0x03U;
    mState.pump.basalTemplateRevision = 5U;
    update();
    press(INPUT_KEY_ENTER); // Open Basal Profiles
    ASSERT_TRUE(shows("Profile 2 (Active)"));
    press(INPUT_KEY_DOWN);  // Focus Profile 2 (Active)
    press(INPUT_KEY_ENTER); // Active slot goes straight to read/edit (no slot menu)
    ASSERT_EQ(sCallback.basalTemplateReads, readsBefore + 1);
    EXPECT_EQ(sCallback.lastReadTemplate, 2U);
    EXPECT_TRUE(shows("Basal Profiles"));

    BasalProfile profile{};
    profile.segmentCount = 1U;
    profile.segments[0] = BasalSegment{0U, 0.75f};
    onQueue([&profile]() {
        sDevice->onBasalTemplateView(BasalTemplateView{RequestId{RequestSource::PUMP_SCREEN, 1U}, 2U, true,
                                                       SafetyRejectReason::NONE, 0U, profile});
    });
    EXPECT_TRUE(shows("Basal Profiles"));

    // Re-request and deliver valid template + non-zero revision
    press(INPUT_KEY_ENTER);
    ASSERT_EQ(sCallback.basalTemplateReads, readsBefore + 2);
    onQueue([&profile]() {
        sDevice->onBasalTemplateView(BasalTemplateView{RequestId{RequestSource::PUMP_SCREEN, 2U}, 2U, true,
                                                       SafetyRejectReason::NONE, 5U, profile});
    });
    EXPECT_FALSE(shows("Basal Profiles"));
    EXPECT_TRUE(shows("Profile 2 (Active)"));
    EXPECT_TRUE(shows("00:00"));
    EXPECT_TRUE(shows("0.75"));

    // Cleanup: navigate back to MainScreen (BasalEditor -> Basal Profiles -> Therapy -> Menu -> Main)
    press(INPUT_KEY_UP);
    press(INPUT_KEY_ENTER); // Back to Basal Profiles (focuses Profile 2)
    press(INPUT_KEY_UP);
    press(INPUT_KEY_UP);
    press(INPUT_KEY_ENTER); // Back to Therapy
    press(INPUT_KEY_UP);
    press(INPUT_KEY_ENTER); // Back to Menu
    press(INPUT_KEY_UP);
    press(INPUT_KEY_ENTER); // Back to MainScreen
}

TEST_F(InsuBoxHmiDeviceTest, basalProfilesMenu_Should_ListSlotsCreateEmptyActivateAndResetNonActive)
{
    // Arrange: slots 1 (active) and 2 configured, slot 3 empty
    const int readsBefore = sCallback.basalTemplateReads;
    const int activatesBefore = sCallback.basalTemplateActivates;
    const int resetsBefore = sCallback.basalTemplateResets;
    mState.pump.activeBasalTemplate = 1U;
    mState.pump.configuredBasalTemplates = 0x03U;
    mState.pump.basalTemplateRevision = 7U;
    update();

    press(INPUT_KEY_DOWN);  // Focus Menu button on MainScreen
    press(INPUT_KEY_ENTER); // Open Menu (focuses Therapy)
    ASSERT_TRUE(shows("Therapy"));
    press(INPUT_KEY_ENTER); // Open Therapy menu
    press(INPUT_KEY_DOWN);  // Focus Basal Schedule
    press(INPUT_KEY_ENTER); // Open Basal Profiles

    // Assert 1: list shows active, configured, and empty slots
    ASSERT_TRUE(shows("Basal Profiles"));
    EXPECT_TRUE(shows("Profile 1 (Active)"));
    EXPECT_TRUE(shows("Profile 2"));
    EXPECT_TRUE(shows("Profile 3 (Empty)"));

    // Act 2: active slot goes straight to read/edit (no intermediate slot menu, no Activate/Reset)
    press(INPUT_KEY_ENTER); // Select Profile 1 (Active)
    EXPECT_EQ(sCallback.basalTemplateReads, readsBefore + 1);
    EXPECT_EQ(sCallback.lastReadTemplate, 1U);
    EXPECT_TRUE(shows("Basal Profiles"));
    EXPECT_FALSE(shows("Activate"));
    EXPECT_FALSE(shows("Reset"));

    // Act 3: inactive configured slot 2 opens slot menu (Edit, Activate, Reset) -> Activate confirm dialog
    press(INPUT_KEY_DOWN);  // Focus Profile 2
    press(INPUT_KEY_ENTER); // Open Profile 2
    EXPECT_TRUE(shows("Edit"));
    EXPECT_TRUE(shows("Activate"));
    EXPECT_TRUE(shows("Reset"));
    press(INPUT_KEY_DOWN);  // Focus Activate
    press(INPUT_KEY_ENTER); // Open Activate Profile 2? confirm dialog
    EXPECT_EQ(sCallback.basalTemplateActivates, activatesBefore);
    ASSERT_TRUE(shows("Activate Profile 2?"));
    EXPECT_TRUE(shows("Replaces Profile 1"));
    // Revision change while Enter is pressed cancels dialog without activating or clicking through on release
    (void)input_report_key(nullptr, INPUT_KEY_ENTER, 1, true, K_FOREVER);
    k_msleep(100);
    mState.pump.basalTemplateRevision = 8U;
    update();
    (void)input_report_key(nullptr, INPUT_KEY_ENTER, 0, true, K_FOREVER);
    k_msleep(100);
    EXPECT_EQ(sCallback.basalTemplateActivates, activatesBefore);
    ASSERT_TRUE(shows("Basal Profiles"));

    // Re-open Profile 2 at revision 8 and confirm Activate
    press(INPUT_KEY_ENTER); // Focus is still on Profile 2
    press(INPUT_KEY_DOWN);  // Focus Activate
    press(INPUT_KEY_ENTER); // Open Activate Profile 2? confirm dialog
    ASSERT_TRUE(shows("Activate Profile 2?"));
    press(INPUT_KEY_ENTER); // Confirm Activate
    EXPECT_EQ(sCallback.basalTemplateActivates, activatesBefore + 1);
    EXPECT_EQ(sCallback.lastActivatedTemplate, 2U);
    EXPECT_EQ(sCallback.lastActivatedRevision, 8U);
    ASSERT_TRUE(shows("Basal Profiles"));

    // Act 4: pump snapshot confirms slot 2 active; a revision change mid-hold must cancel Reset
    mState.pump.activeBasalTemplate = 2U;
    mState.pump.basalTemplateRevision = 9U;
    update();
    ASSERT_TRUE(shows("Profile 2 (Active)"));
    press(INPUT_KEY_UP);    // Focus Profile 1
    press(INPUT_KEY_ENTER); // Open Profile 1 (revision 9)
    ASSERT_TRUE(shows("Reset"));
    press(INPUT_KEY_DOWN);  // Focus Activate
    press(INPUT_KEY_DOWN);  // Focus Reset
    press(INPUT_KEY_ENTER); // Open Reset Profile 1 confirm
    ASSERT_TRUE(shows("Reset Profile 1"));
    (void)input_report_key(nullptr, INPUT_KEY_ENTER, 1, true, K_FOREVER);
    k_msleep(400);
    mState.pump.basalTemplateRevision = 10U; // Phone replaced a schedule mid-hold
    update();
    k_msleep(1200);
    (void)input_report_key(nullptr, INPUT_KEY_ENTER, 0, true, K_FOREVER);
    k_msleep(100);
    EXPECT_EQ(sCallback.basalTemplateResets, resetsBefore);
    ASSERT_TRUE(shows("Basal Profiles"));

    // Re-open Profile 1 at revision 10 and complete the hold -> Reset dispatches with revision 10
    press(INPUT_KEY_ENTER); // Focus is still on Profile 1
    ASSERT_TRUE(shows("Reset"));
    press(INPUT_KEY_DOWN);  // Focus Activate
    press(INPUT_KEY_DOWN);  // Focus Reset
    press(INPUT_KEY_ENTER); // Open Reset Profile 1 confirm
    ASSERT_TRUE(shows("Reset Profile 1"));
    (void)input_report_key(nullptr, INPUT_KEY_ENTER, 1, true, K_FOREVER);
    k_msleep(1600);
    (void)input_report_key(nullptr, INPUT_KEY_ENTER, 0, true, K_FOREVER);
    k_msleep(100);
    EXPECT_EQ(sCallback.basalTemplateResets, resetsBefore + 1);
    EXPECT_EQ(sCallback.lastResetTemplate, 1U);
    EXPECT_EQ(sCallback.lastResetRevision, 10U);
    ASSERT_TRUE(shows("Basal Profiles"));

    // Act 5: empty slot 3 goes straight into fail-safe 0.00 U/h editor (no intermediate Create menu)
    press(INPUT_KEY_DOWN);  // Focus Profile 2
    press(INPUT_KEY_DOWN);  // Focus Profile 3 (Empty)
    press(INPUT_KEY_ENTER); // Straight into editor for new Profile 3
    EXPECT_FALSE(shows("Create"));
    EXPECT_TRUE(shows("Profile 3"));
    EXPECT_TRUE(shows("00:00"));
    EXPECT_TRUE(shows("0.00"));
}

extern const lv_image_dsc_t logo_flat_displ;

namespace
{
    struct FakeSplashDisplayData
    {
        enum display_pixel_format pixelFormat
        {
            PIXEL_FORMAT_RGB_565
        };
        uint32_t writeCalls{0U};
        uint32_t pixelsWritten{0U};
        uint32_t violetPixels{0U};
        uint32_t greyPixels{0U};
        uint32_t blackPixels{0U};
        bool bufferSizeValid{true};
        int failOnCall{-1};
    };

    int fakeSplashWrite(const struct device *dev, const uint16_t x, const uint16_t y,
                        const struct display_buffer_descriptor *desc, const void *buf)
    {
        auto *data = static_cast<FakeSplashDisplayData *>(dev->data);
        if (data->failOnCall >= 0 && static_cast<int>(data->writeCalls) == data->failOnCall)
        {
            return -EIO;
        }
        ++data->writeCalls;
        const uint32_t expectedBytes = static_cast<uint32_t>(desc->width) * static_cast<uint32_t>(desc->height) * 2U;
        if (desc->pitch != desc->width || desc->buf_size != expectedBytes || desc->buf_size > 128U ||
            static_cast<uint32_t>(x) + desc->width > 284U || static_cast<uint32_t>(y) + desc->height > 76U)
        {
            data->bufferSizeValid = false;
            return -EINVAL;
        }
        const auto *pixels = static_cast<const uint16_t *>(buf);
        const uint32_t count = static_cast<uint32_t>(desc->width) * static_cast<uint32_t>(desc->height);
        for (uint32_t i = 0U; i < count; ++i)
        {
            if (pixels[i] == 0x0000U)
            {
                ++data->blackPixels;
            }
            else if (pixels[i] == 0xA81FU)
            {
                ++data->violetPixels;
            }
            else if (pixels[i] == 0x528BU)
            {
                ++data->greyPixels;
            }
        }
        data->pixelsWritten += count;
        return 0;
    }

    void fakeSplashGetCaps(const struct device *dev, struct display_capabilities *caps)
    {
        const auto *data = static_cast<const FakeSplashDisplayData *>(dev->data);
        std::memset(caps, 0, sizeof(*caps));
        caps->x_resolution = 284U;
        caps->y_resolution = 76U;
        caps->current_pixel_format = data->pixelFormat;
    }

    static DEVICE_API(display, sFakeSplashApi) = {
        .write = fakeSplashWrite,
        .get_capabilities = fakeSplashGetCaps,
    };
} // namespace

TEST(BootSplashTest, writeSplashImage_Should_ExpandIndexedLogoIntoRgb565RowsAndPropagateErrors)
{
    // Arrange
    FakeSplashDisplayData fakeData{};
    struct device_state fakeState{};
    fakeState.initialized = true;
    fakeState.init_res = 0U;
    struct device fakeDev{};
    fakeDev.name = "fake_splash_display";
    fakeDev.api = &sFakeSplashApi;
    fakeDev.state = &fakeState;
    fakeDev.data = &fakeData;

    // Act
    const int rc = InsuBoxHmiDevice::writeSplashImage(&fakeDev, logo_flat_displ);

    // Assert
    EXPECT_EQ(rc, 0);
    EXPECT_TRUE(fakeData.bufferSizeValid);
    EXPECT_EQ(fakeData.pixelsWritten, 284U * 76U);
    EXPECT_GT(fakeData.blackPixels, 15000U);
    EXPECT_GT(fakeData.violetPixels, 3500U);
    EXPECT_GT(fakeData.greyPixels, 1500U);

    // Act: propagate display write error
    FakeSplashDisplayData errData{};
    errData.failOnCall = 3;
    fakeDev.data = &errData;
    const int errRc = InsuBoxHmiDevice::writeSplashImage(&fakeDev, logo_flat_displ);

    // Assert
    EXPECT_EQ(errRc, -EIO);
}

TEST_F(InsuBoxHmiDeviceTest, FlightModeFromPhoneShowsNoticeAndSettingsTogglesFlightMode)
{
    // Arrange: reset shared screen to MainScreen regardless of previous test state
    onQueue([]() { sDevice->showMainScreen(); });
    const int requestsBefore = sCallback.flightModeRequests;
    mState.flightMode = true;
    mState.phoneFlightModeSequence = 1U;

    // Act: phone triggers flight mode -> notice overlay is displayed
    update();

    // Assert
    EXPECT_TRUE(shows("Flight Mode ON"));

    // Act: dismiss notice, open Menu -> Settings -> Flight Mode (currently ON) -> click disables it
    press(INPUT_KEY_ENTER);
    ASSERT_FALSE(shows("Flight Mode ON"));
    press(INPUT_KEY_ENTER); // Open Menu
    for (int i = 0; i < 8; ++i)
    {
        press(INPUT_KEY_DOWN); // Move down to Settings
    }
    press(INPUT_KEY_ENTER); // Open Settings
    ASSERT_TRUE(shows("Flight Mode"));
    press(INPUT_KEY_DOWN);  // Move from Phone Pairing to Flight Mode
    press(INPUT_KEY_ENTER); // Toggle Flight Mode OFF

    // Assert
    EXPECT_EQ(sCallback.flightModeRequests, requestsBefore + 1);
    EXPECT_FALSE(sCallback.lastFlightModeEnable);

    // Act: re-enable Flight Mode from Settings -> confirm dialog -> Enable
    mState.flightMode = false;
    update();
    press(INPUT_KEY_ENTER); // Open Flight Mode? confirm dialog
    ASSERT_TRUE(shows("Flight Mode?"));
    press(INPUT_KEY_ENTER); // Confirm Enable

    // Assert
    EXPECT_EQ(sCallback.flightModeRequests, requestsBefore + 2);
    EXPECT_TRUE(sCallback.lastFlightModeEnable);
}
