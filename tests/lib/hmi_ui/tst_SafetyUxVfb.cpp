#include "VfbEncoderHarness.h"
#include <AlarmOverlay.h>
#include <BolusScreen.h>
#include <HoldConfirmScreen.h>
#include <MainScreen.h>
#include <UiTheme.h>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <gtest/gtest.h>
#include <lvgl.h>
#include <sys/stat.h>

namespace
{
    constexpr int32_t W = hmi_ui::DISPLAY_WIDTH;
    constexpr int32_t H = hmi_ui::DISPLAY_HEIGHT;

#if LV_USE_SNAPSHOT
    std::array<uint16_t, static_cast<size_t>(W *H)> sSafetyFb{};

    void renderCurrentScreenToPpm(const char *name)
    {
        lv_obj_update_layout(lv_screen_active());
        lv_refr_now(lv_display_get_default());

        // Capture framebuffer via a snapshot draw buffer of the active screen.
        lv_draw_buf_t *snap = lv_snapshot_take(lv_screen_active(), LV_COLOR_FORMAT_RGB565);
        ASSERT_NE(snap, nullptr);
        ASSERT_EQ(snap->header.w, static_cast<uint32_t>(W));
        ASSERT_EQ(snap->header.h, static_cast<uint32_t>(H));

        const uint8_t *rowPtr = snap->data;
        for (int32_t y = 0; y < H; ++y)
        {
            const auto *pixels = reinterpret_cast<const uint16_t *>(rowPtr);
            for (int32_t x = 0; x < W; ++x)
            {
                sSafetyFb[static_cast<size_t>(y * W + x)] = pixels[x];
            }
            rowPtr += snap->header.stride;
        }
        lv_draw_buf_destroy(snap);

        const char *outDir = std::getenv("HMI_VFB_PR2_OUT_DIR");
        if (outDir == nullptr || outDir[0] == '\0')
        {
            outDir = "/tmp/insubox_hmi_vfb_pr2";
        }
        (void)mkdir(outDir, 0755);

        char path[256];
        snprintf(path, sizeof(path), "%s/%s.ppm", outDir, name);
        FILE *f = std::fopen(path, "wb");
        if (f == nullptr)
        {
            return;
        }
        std::fprintf(f, "P6\n%d %d\n255\n", static_cast<int>(W), static_cast<int>(H));
        for (uint16_t rgb565 : sSafetyFb)
        {
            const uint8_t r = static_cast<uint8_t>(((rgb565 >> 11) & 0x1FU) * 255U / 31U);
            const uint8_t g = static_cast<uint8_t>(((rgb565 >> 5) & 0x3FU) * 255U / 63U);
            const uint8_t b = static_cast<uint8_t>((rgb565 & 0x1FU) * 255U / 31U);
            const uint8_t rgb[3] = {r, g, b};
            std::fwrite(rgb, 1, 3, f);
        }
        std::fclose(f);
    }

    size_t countNonBlackSafetyPixels()
    {
        size_t count = 0U;
        for (uint16_t px : sSafetyFb)
        {
            if (px != 0U)
            {
                ++count;
            }
        }
        return count;
    }
#endif // LV_USE_SNAPSHOT

    HmiState makeSafetyState(float maxBolus = 15.0f, float delivered1h = 2.5f, float max1h = 20.0f)
    {
        HmiState st{};
        st.pump.timeZone.source = TimeZoneSource::OTHER; // UTC
        st.hasPumpState = true;
        st.pump.safetyLimits.maxSingleBolusUnits = maxBolus;
        st.pump.safetyLimits.maxHourlyDeliveryUnits = max1h;
        st.pump.deliveredLastHourUnits = delivered1h;
        return st;
    }

    void resetScreen()
    {
        if (lv_display_get_default() == nullptr)
        {
            lv_init();
            static std::array<uint16_t, static_cast<size_t>(W * H)> drawBuf{};
            lv_display_t *disp = lv_display_create(W, H);
            lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
            lv_display_set_buffers(disp, drawBuf.data(), nullptr, sizeof(drawBuf), LV_DISPLAY_RENDER_MODE_PARTIAL);
            lv_group_set_default(lv_group_create());
        }
        lv_obj_clean(lv_screen_active());
    }
} // namespace

TEST(SafetyUxVfbTest, bolusScreen_Should_DisableRolloverAndCapAtSafetyLimit)
{
    // Arrange
    resetScreen();
    hmi_ui::BolusScreen screen{};
    float acceptedAmount = -1.0f;
    int cancelCount = 0;
    struct Ctx
    {
        float *accepted;
        int *cancels;
    } ctx{&acceptedAmount, &cancelCount};

    hmi_ui::BolusScreenCallbacks cbs{};
    cbs.userData = &ctx;
    cbs.onNext = [](void *ud, float amt) { *(static_cast<Ctx *>(ud)->accepted) = amt; };
    cbs.onCancel = [](void *ud) { ++(*(static_cast<Ctx *>(ud)->cancels)); };

    // Act & Assert — cap at 4.50 U, no rollover below 0.00 U, limit warning hidden when comfortably below cap
    screen.create(lv_screen_active(), makeSafetyState(4.5f, 2.5f, 20.0f), cbs);
    EXPECT_FLOAT_EQ(screen.maxUnits(), 4.5f);
    EXPECT_FLOAT_EQ(screen.getValueUnits(), 0.0f);
    EXPECT_FALSE(screen.isLimitWarningVisible());

    lv_spinbox_decrement(screen.spinbox());
    EXPECT_FLOAT_EQ(screen.getValueUnits(), 0.0f);

    // Clicking Next at 0.00 U must not proceed
    lv_obj_send_event(screen.nextButton(), LV_EVENT_CLICKED, nullptr);
    EXPECT_FLOAT_EQ(acceptedAmount, -1.0f);

    // Step up on the default 1.00 U digit
    lv_spinbox_increment(screen.spinbox());
    EXPECT_NEAR(screen.getValueUnits(), 1.00f, 0.001f);

    // Move to 0.10 U digit and step up
    lv_spinbox_step_next(screen.spinbox());
    lv_spinbox_increment(screen.spinbox());
    EXPECT_NEAR(screen.getValueUnits(), 1.10f, 0.001f);

    // Clamp at maxSingleBolusUnits and verify no rollover above max + limit warning appears
    screen.setValueUnits(10.0f);
    EXPECT_FLOAT_EQ(screen.getValueUnits(), 4.5f);
    EXPECT_TRUE(screen.isLimitWarningVisible());
    lv_spinbox_increment(screen.spinbox());
    EXPECT_FLOAT_EQ(screen.getValueUnits(), 4.5f);

    lv_obj_send_event(screen.nextButton(), LV_EVENT_CLICKED, nullptr);
    EXPECT_FLOAT_EQ(acceptedAmount, 4.5f);

    lv_obj_send_event(screen.cancelButton(), LV_EVENT_CLICKED, nullptr);
    EXPECT_EQ(cancelCount, 1);

    screen.reset();
    lv_obj_clean(lv_screen_active());
}

TEST(SafetyUxVfbTest, holdConfirmScreen_Should_RequireFull1500msHold)
{
    // Arrange
    resetScreen();
    hmi_ui::HoldConfirmScreen screen{};
    int confirmedCount = 0;
    int cancelCount = 0;
    struct Ctx
    {
        int *confirmed;
        int *cancels;
    } ctx{&confirmedCount, &cancelCount};

    hmi_ui::HoldConfirmConfig cfg{};
    cfg.title = "Bolus 3.25 U";
    cfg.subtitle = "Hold ENTER 1.5s to deliver";
    cfg.tone = hmi_ui::HoldConfirmTone::NORMAL;
    cfg.holdDurationMs = 1500U;

    hmi_ui::HoldConfirmCallbacks cbs{};
    cbs.userData = &ctx;
    cbs.onConfirmed = [](void *ud) { ++(*(static_cast<Ctx *>(ud)->confirmed)); };
    cbs.onCancel = [](void *ud) { ++(*(static_cast<Ctx *>(ud)->cancels)); };

    screen.create(lv_screen_active(), cfg, cbs);

    // Act — press and release early (700 ms < 1500 ms)
    lv_obj_send_event(screen.holdButton(), LV_EVENT_PRESSED, nullptr);
    lv_tick_inc(700U);
    lv_timer_handler();
    EXPECT_GT(screen.progressPercent(), 30);
    EXPECT_EQ(confirmedCount, 0);

    lv_obj_send_event(screen.holdButton(), LV_EVENT_RELEASED, nullptr);
    EXPECT_EQ(screen.progressPercent(), 0);
    EXPECT_EQ(confirmedCount, 0);

    // Act — hold full 1550 ms
    lv_obj_send_event(screen.holdButton(), LV_EVENT_PRESSED, nullptr);
    lv_tick_inc(1550U);
    lv_timer_handler();

    // Assert
    EXPECT_EQ(confirmedCount, 1);
    EXPECT_EQ(screen.progressPercent(), 100);

    lv_obj_send_event(screen.cancelButton(), LV_EVENT_CLICKED, nullptr);
    EXPECT_EQ(cancelCount, 1);

    screen.reset();
    lv_obj_clean(lv_screen_active());
}

TEST(SafetyUxVfbTest, alarmOverlay_Should_DismissAndInvokeCallback)
{
    // Arrange
    resetScreen();
    hmi_ui::AlarmOverlay overlay{};
    int dismissedCount = 0;

    hmi_ui::AlarmOverlayContent content{};
    content.severity = AlarmSeverity::CRITICAL;
    content.title = "Occlusion";
    content.detail = "Check tubing & site";
    content.badge = "1/3";
    content.buttonText = "Ack";

    hmi_ui::AlarmOverlayCallbacks cbs{};
    cbs.userData = &dismissedCount;
    cbs.onDismiss = [](void *ud) { ++(*static_cast<int *>(ud)); };

    // Act
    overlay.show(lv_screen_active(), nullptr, content, cbs);
    EXPECT_TRUE(overlay.isOpen());
    ASSERT_NE(overlay.actionButton(), nullptr);

    lv_obj_send_event(overlay.actionButton(), LV_EVENT_CLICKED, nullptr);

    // Assert
    EXPECT_FALSE(overlay.isOpen());
    EXPECT_EQ(dismissedCount, 1);
}

TEST(SafetyUxVfbTest, encoderClickThrough_BolusDigitSelectAndHoldConfirm_Should_NotTriggerStopOnRelease)
{
    // Arrange — full MainScreen -> BolusScreen -> HoldConfirmScreen -> MainScreen (active bolus) flow
    resetScreen();
    hmi_test::VfbEncoderHarness encoder{};
    encoder.init(lv_group_get_default());

    struct FlowContext
    {
        hmi_ui::MainScreen mainScreen{};
        hmi_ui::BolusScreen bolusScreen{};
        hmi_ui::HoldConfirmScreen holdScreen{};
        hmi_test::VfbEncoderHarness *encoder{nullptr};
        HmiState state{};
        float requestedBolus{0.0f};
        int bolusRequests{0};
        int stopRequests{0};

        void showMain()
        {
            bolusScreen.reset();
            holdScreen.reset();
            lv_obj_clean(lv_screen_active());
            hmi_ui::MainScreenCallbacks cbs{};
            cbs.userData = this;
            cbs.onBolus = [](void *ud) { static_cast<FlowContext *>(ud)->showBolus(); };
            cbs.onStop = [](void *ud) { ++(static_cast<FlowContext *>(ud)->stopRequests); };
            mainScreen.create(lv_screen_active(), cbs);
            mainScreen.update(state);
            lv_group_set_editing(lv_group_get_default(), false);
        }

        void showBolus()
        {
            mainScreen.reset();
            holdScreen.reset();
            lv_obj_clean(lv_screen_active());
            hmi_ui::BolusScreenCallbacks cbs{};
            cbs.userData = this;
            cbs.onNext = [](void *ud, float amt) {
                auto *ctx = static_cast<FlowContext *>(ud);
                ctx->requestedBolus = amt;
                ctx->showHoldConfirm();
            };
            cbs.onCancel = [](void *ud) { static_cast<FlowContext *>(ud)->showMain(); };
            bolusScreen.create(lv_screen_active(), state, cbs);
        }

        void showHoldConfirm()
        {
            mainScreen.reset();
            bolusScreen.reset();
            lv_obj_clean(lv_screen_active());
            hmi_ui::HoldConfirmConfig cfg{"Bolus 3.25 U", "Hold ENTER 1.5s to deliver", hmi_ui::HoldConfirmTone::NORMAL,
                                          1500U};
            hmi_ui::HoldConfirmCallbacks cbs{};
            cbs.userData = this;
            cbs.onConfirmed = [](void *ud) {
                auto *ctx = static_cast<FlowContext *>(ud);
                ctx->encoder->swallowUntilRelease();
                ++(ctx->bolusRequests);
                ctx->state.pump.activeMode = PumpActiveMode::DELIVERING_BOLUS;
                ctx->state.hasBolusProgress = true;
                ctx->state.bolusProgress.requestedAmount = ctx->requestedBolus;
                ctx->state.bolusProgress.deliveredAmount = 0.0f;
                ctx->state.bolusProgress.completed = false;
                ctx->showMain();
            };
            cbs.onCancel = [](void *ud) { static_cast<FlowContext *>(ud)->showBolus(); };
            holdScreen.create(lv_screen_active(), cfg, cbs);
        }
    } flow{};

    flow.encoder = &encoder;
    flow.state = makeSafetyState(15.0f, 2.5f, 20.0f);
    flow.state.pump.primed = true;
    flow.state.pump.deliveryReady = true;
    flow.state.pump.reservoirAttached = true;
    flow.state.pump.reservoirLevelKnown = true;
    flow.state.pump.reservoirLevelUnits = 150.0f;
    flow.showMain();

    // Act 1 — Click Bolus on MainScreen -> enters BolusScreen editing 1.00 U digit
    encoder.clickEnter();
    ASSERT_TRUE(flow.bolusScreen.isCreated());

    // Act 2 — Press physical DOWN at 0.00 U (must not rollover), then dial 3.25 U with physical UP digit-by-digit
    encoder.pressDown(1);
    EXPECT_FLOAT_EQ(flow.bolusScreen.getValueUnits(), 0.0f);

    encoder.pressUp(3);   // 03.00 U (ones digit)
    encoder.clickEnter(); // advance to 0.10 U digit
    encoder.pressUp(2);   // 03.20 U
    encoder.clickEnter(); // advance to 0.01 U digit
    encoder.pressUp(5);   // 03.25 U
    EXPECT_NEAR(flow.bolusScreen.getValueUnits(), 3.25f, 0.001f);

    // Act 3 — Long-press ENTER to exit edit mode, press DOWN to Next, click ENTER -> HoldConfirmScreen
    encoder.longPressEnter();
    encoder.pressDown(1);
    encoder.clickEnter();
    ASSERT_TRUE(flow.holdScreen.isCreated());

    // Act 4 — Short hold (700 ms) + release must cancel hold and NOT deliver
    encoder.pressEnter();
    encoder.tick(700U);
    encoder.releaseEnter();
    EXPECT_EQ(flow.bolusRequests, 0);
    EXPECT_EQ(flow.holdScreen.progressPercent(), 0);

    // Act 5 — Full 1.5 s hold confirms and returns to MainScreen (Stop focused) WHILE ENTER IS STILL HELD
    encoder.pressEnter();
    encoder.tick(1550U);
    EXPECT_EQ(flow.bolusRequests, 1);
    EXPECT_TRUE(flow.mainScreen.isCreated());

    // Keep ENTER held 200 ms longer, then release -> lingering hold/release MUST NOT stop the bolus!
    encoder.tick(200U);
    encoder.releaseEnter();
    encoder.tick(50U);
    EXPECT_EQ(flow.stopRequests, 0);

    // Act 6 — A fresh deliberate ENTER click on MainScreen DOES trigger Stop
    encoder.clickEnter();
    EXPECT_EQ(flow.stopRequests, 1);

    flow.mainScreen.reset();
    encoder.cleanup();
    lv_obj_clean(lv_screen_active());
}

TEST(SafetyUxVfbTest, encoderClickThrough_AlarmOverlay_Should_AcknowledgeAndRestoreFocus)
{
    // Arrange
    resetScreen();
    hmi_test::VfbEncoderHarness encoder{};
    encoder.init(lv_group_get_default());

    int bolusClicked = 0;
    hmi_ui::MainScreen mainScreen{};
    hmi_ui::MainScreenCallbacks mainCbs{};
    mainCbs.userData = &bolusClicked;
    mainCbs.onBolus = [](void *ud) { ++(*static_cast<int *>(ud)); };
    mainScreen.create(lv_screen_active(), mainCbs);
    HmiState st = makeSafetyState();
    st.pump.primed = true;
    st.pump.deliveryReady = true;
    st.pump.reservoirAttached = true;
    mainScreen.update(st);

    int dismissed = 0;
    hmi_ui::AlarmOverlay overlay{};
    hmi_ui::AlarmOverlayContent content{AlarmSeverity::CRITICAL, "Occlusion", "Check tubing & site", "1/2", "Ack"};
    hmi_ui::AlarmOverlayCallbacks overlayCbs{};
    overlayCbs.userData = &dismissed;
    overlayCbs.onDismiss = [](void *ud) { ++(*static_cast<int *>(ud)); };
    overlay.show(lv_screen_active(), encoder.indev(), content, overlayCbs);

    // Act — first ENTER acknowledges overlay (does not click Bolus underneath)
    encoder.clickEnter();
    EXPECT_FALSE(overlay.isOpen());
    EXPECT_EQ(dismissed, 1);
    EXPECT_EQ(bolusClicked, 0);

    // Act — second ENTER clicks Bolus on the restored MainScreen group
    encoder.clickEnter();
    EXPECT_EQ(bolusClicked, 1);

    mainScreen.reset();
    encoder.cleanup();
    lv_obj_clean(lv_screen_active());
}

TEST(SafetyUxVfbTest, encoderClickThrough_StopConfirmDialog_Should_SupportCancelAndConfirm)
{
    // Arrange
    resetScreen();
    hmi_test::VfbEncoderHarness encoder{};
    encoder.init(lv_group_get_default());

    int stopConfirmed = 0;
    int stopCanceled = 0;
    struct Ctx
    {
        int *confirmed;
        int *canceled;
    } ctx{&stopConfirmed, &stopCanceled};

    hmi_ui::AlarmOverlay overlay{};
    hmi_ui::AlarmOverlayContent content{
        AlarmSeverity::CRITICAL, "Stop Bolus?", "Delivered 1.25 / 3.00 U", nullptr, "Stop", "Cancel"};
    hmi_ui::AlarmOverlayCallbacks cbs{};
    cbs.userData = &ctx;
    cbs.onDismiss = [](void *ud) { ++(*(static_cast<Ctx *>(ud)->confirmed)); };
    cbs.onSecondary = [](void *ud) { ++(*(static_cast<Ctx *>(ud)->canceled)); };

    // Act 1 — step to Cancel and click ENTER -> cancels without stopping
    overlay.show(lv_screen_active(), encoder.indev(), content, cbs);
    ASSERT_NE(overlay.secondaryButton(), nullptr);
    encoder.step(1);
    encoder.clickEnter();
    EXPECT_FALSE(overlay.isOpen());
    EXPECT_EQ(stopCanceled, 1);
    EXPECT_EQ(stopConfirmed, 0);

    // Act 2 — re-open and click focused Stop button -> confirms stop
    overlay.show(lv_screen_active(), encoder.indev(), content, cbs);
    encoder.clickEnter();
    EXPECT_FALSE(overlay.isOpen());
    EXPECT_EQ(stopConfirmed, 1);
    EXPECT_EQ(stopCanceled, 1);

    encoder.cleanup();
    lv_obj_clean(lv_screen_active());
}

TEST(SafetyUxVfbTest, mainScreen_Should_ShowCriticalAlarmAndBlockBolusUntilCleared)
{
    // Arrange
    resetScreen();
    hmi_test::VfbEncoderHarness encoder{};
    encoder.init(lv_group_get_default());

    int bolusClicks = 0;
    int menuClicks = 0;
    struct Ctx
    {
        int *bolus;
        int *menu;
    } ctx{&bolusClicks, &menuClicks};

    hmi_ui::MainScreen mainScreen{};
    hmi_ui::MainScreenCallbacks cbs{};
    cbs.userData = &ctx;
    cbs.onBolus = [](void *ud) { ++(*(static_cast<Ctx *>(ud)->bolus)); };
    cbs.onMenu = [](void *ud) { ++(*(static_cast<Ctx *>(ud)->menu)); };
    mainScreen.create(lv_screen_active(), cbs);

    HmiState st = makeSafetyState();
    st.pump.primed = true;
    st.pump.deliveryReady = true;
    st.pump.reservoirAttached = true;
    st.pump.reservoirLevelKnown = true;
    st.pump.reservoirLevelUnits = 150.0f;
    st.pump.effectiveBasalRateUph = 0.85f;
    st.pump.annunciations.updateAnnunciation(AnnunciationType::OCCLUSION_DETECTED, false);

    // Act — active CRITICAL alarm hides Bolus and focuses Menu even when pump.faultLockout is false
    mainScreen.update(st);
    encoder.clickEnter();
    EXPECT_EQ(bolusClicks, 0);
    EXPECT_EQ(menuClicks, 1);

    // Act — clearing the CRITICAL alarm restores Bolus
    st.pump.annunciations.updateAnnunciation(AnnunciationType::OCCLUSION_DETECTED, true);
    mainScreen.update(st);
    encoder.pressUp(1);
    encoder.clickEnter();
    EXPECT_EQ(bolusClicks, 1);

    mainScreen.reset();
    encoder.cleanup();
    lv_obj_clean(lv_screen_active());
}

TEST(SafetyUxVfbTest, holdConfirm_Should_CancelWhenInterleavedKeyBreaksEnterHold)
{
    // Arrange — raw keypad samples matching board driver: ENTER down -> LEFT down -> LEFT up -> ENTER up
    resetScreen();
    hmi_test::VfbEncoderHarness encoder{};
    encoder.init(lv_group_get_default());

    int confirmed = 0;
    struct Ctx
    {
        hmi_test::VfbEncoderHarness *enc;
        int *confirmed;
    } ctx{&encoder, &confirmed};

    hmi_ui::HoldConfirmScreen screen{};
    hmi_ui::HoldConfirmConfig cfg{"Bolus 2.00 U", "Hold ENTER 1.5s to deliver", hmi_ui::HoldConfirmTone::NORMAL, 1500U};
    hmi_ui::HoldConfirmCallbacks cbs{};
    cbs.userData = &ctx;
    cbs.onConfirmed = [](void *ud) { ++(*(static_cast<Ctx *>(ud)->confirmed)); };
    cbs.isEnterStillHeld = [](void *ud) { return static_cast<Ctx *>(ud)->enc->isEnterHeldContinuously(); };
    screen.create(lv_screen_active(), cfg, cbs);

    // Act — ENTER down at 0 ms, LEFT down at 100 ms, LEFT up at 150 ms, ENTER up at 200 ms, then wait 2000 ms
    encoder.setRawKey(LV_KEY_ENTER, LV_INDEV_STATE_PRESSED);
    encoder.tick(100U);
    encoder.setRawKey(LV_KEY_LEFT, LV_INDEV_STATE_PRESSED);
    encoder.tick(50U);
    encoder.setRawKey(LV_KEY_LEFT, LV_INDEV_STATE_RELEASED);
    encoder.tick(50U);
    encoder.setRawKey(LV_KEY_ENTER, LV_INDEV_STATE_RELEASED);
    encoder.tick(2000U);

    // Assert — interrupted hold must NEVER confirm
    EXPECT_EQ(confirmed, 0);
    EXPECT_EQ(screen.progressPercent(), 0);

    // Act — a fresh uninterrupted 1.5 s ENTER hold confirms normally
    lv_group_focus_obj(screen.holdButton());
    encoder.setRawKey(LV_KEY_ENTER, LV_INDEV_STATE_PRESSED);
    encoder.tick(1550U);
    encoder.setRawKey(LV_KEY_ENTER, LV_INDEV_STATE_RELEASED);
    EXPECT_EQ(confirmed, 1);

    screen.reset();
    encoder.cleanup();
    lv_obj_clean(lv_screen_active());
}

TEST(SafetyUxVfbTest, modalTakeoverDuringHold_Should_CancelHoldAndNotAutoAcknowledge)
{
    // Arrange
    resetScreen();
    hmi_test::VfbEncoderHarness encoder{};
    encoder.init(lv_group_get_default());

    int confirmed = 0;
    int dismissed = 0;
    struct Ctx
    {
        hmi_test::VfbEncoderHarness *enc;
        int *confirmed;
        int *dismissed;
    } ctx{&encoder, &confirmed, &dismissed};

    hmi_ui::HoldConfirmScreen holdScreen{};
    hmi_ui::HoldConfirmConfig cfg{"Prime Pump", "Disconnect infusion set!", hmi_ui::HoldConfirmTone::WARNING, 1500U};
    hmi_ui::HoldConfirmCallbacks holdCbs{};
    holdCbs.userData = &ctx;
    holdCbs.onConfirmed = [](void *ud) { ++(*(static_cast<Ctx *>(ud)->confirmed)); };
    holdCbs.isEnterStillHeld = [](void *ud) { return static_cast<Ctx *>(ud)->enc->isEnterHeldContinuously(); };
    holdScreen.create(lv_screen_active(), cfg, holdCbs);

    // Act 1 — press ENTER on Hold, tick 300 ms, then modal AlarmOverlay takes over (matching prepareModalTakeover)
    encoder.pressEnter();
    encoder.tick(300U);
    EXPECT_TRUE(holdScreen.isHolding());

    holdScreen.cancelHold();
    encoder.swallowUntilReleaseIfHeld();
    hmi_ui::AlarmOverlay overlay{};
    hmi_ui::AlarmOverlayContent content{AlarmSeverity::CRITICAL, "Battery Empty", "Charge immediately", nullptr, "Ack"};
    hmi_ui::AlarmOverlayCallbacks overlayCbs{};
    overlayCbs.userData = &ctx;
    overlayCbs.onDismiss = [](void *ud) { ++(*(static_cast<Ctx *>(ud)->dismissed)); };
    overlay.show(lv_screen_active(), encoder.indev(), content, overlayCbs);

    // Release ENTER and advance 1500 ms -> neither Ack nor Hold confirmation may fire
    encoder.releaseEnter();
    encoder.tick(1500U);
    EXPECT_EQ(dismissed, 0);
    EXPECT_EQ(confirmed, 0);
    EXPECT_TRUE(overlay.isOpen());

    // Act 2 — fresh click acknowledges alarm; fresh 1.5 s hold confirms
    encoder.clickEnter();
    EXPECT_EQ(dismissed, 1);
    EXPECT_FALSE(overlay.isOpen());
    EXPECT_EQ(confirmed, 0);

    encoder.pressEnter();
    encoder.tick(1550U);
    encoder.releaseEnter();
    EXPECT_EQ(confirmed, 1);

    holdScreen.reset();
    encoder.cleanup();
    lv_obj_clean(lv_screen_active());
}

TEST(SafetyUxVfbTest, stopCallback_Should_ConfirmOnlyDuringBolusAndImmediateDuringPrimeAndRetract)
{
    // Arrange
    resetScreen();
    hmi_test::VfbEncoderHarness encoder{};
    encoder.init(lv_group_get_default());

    struct StopCtx
    {
        HmiState state{};
        hmi_ui::MainScreen mainScreen{};
        hmi_ui::AlarmOverlay overlay{};
        hmi_test::VfbEncoderHarness *enc{nullptr};
        int immediateStops{0};
        int confirmDialogs{0};
    } ctx{};
    ctx.enc = &encoder;
    ctx.state = makeSafetyState();
    ctx.state.pump.primed = true;
    ctx.state.pump.deliveryReady = true;
    ctx.state.pump.reservoirAttached = true;

    hmi_ui::MainScreenCallbacks cbs{};
    cbs.userData = &ctx;
    cbs.onStop = [](void *ud) {
        auto *c = static_cast<StopCtx *>(ud);
        if (c->state.pump.activeMode == PumpActiveMode::DELIVERING_BOLUS)
        {
            ++c->confirmDialogs;
            hmi_ui::AlarmOverlayContent content{
                AlarmSeverity::CRITICAL, "Stop Bolus?", "Delivered 1.00 / 3.00 U", nullptr, "Stop", "Cancel"};
            c->overlay.show(lv_screen_active(), c->enc->indev(), content, {});
        }
        else
        {
            ++c->immediateStops;
        }
    };
    ctx.mainScreen.create(lv_screen_active(), cbs);

    // Act & Assert — PRIMING stops immediately
    ctx.state.pump.activeMode = PumpActiveMode::PRIMING;
    ctx.mainScreen.update(ctx.state);
    encoder.clickEnter();
    EXPECT_EQ(ctx.immediateStops, 1);
    EXPECT_EQ(ctx.confirmDialogs, 0);

    // Act & Assert — RETRACTING stops immediately
    ctx.state.pump.activeMode = PumpActiveMode::RETRACTING;
    ctx.mainScreen.update(ctx.state);
    encoder.clickEnter();
    EXPECT_EQ(ctx.immediateStops, 2);
    EXPECT_EQ(ctx.confirmDialogs, 0);

    // Act & Assert — DELIVERING_BOLUS opens Stop Bolus? confirmation dialog
    ctx.state.pump.activeMode = PumpActiveMode::DELIVERING_BOLUS;
    ctx.mainScreen.update(ctx.state);
    encoder.clickEnter();
    EXPECT_EQ(ctx.immediateStops, 2);
    EXPECT_EQ(ctx.confirmDialogs, 1);
    EXPECT_TRUE(ctx.overlay.isOpen());

    ctx.overlay.close();
    ctx.mainScreen.reset();
    encoder.cleanup();
    lv_obj_clean(lv_screen_active());
}

#if LV_USE_SNAPSHOT
TEST(SafetyUxVfbTest, renderPr2ContactSheetScreens)
{
    // 1. Bolus entry (0.00 U)
    {
        resetScreen();
        hmi_ui::BolusScreen screen{};
        screen.create(lv_screen_active(), makeSafetyState(15.0f, 2.5f, 20.0f), {});
        renderCurrentScreenToPpm("01_bolus_entry");
        EXPECT_GT(countNonBlackSafetyPixels(), 500U);
        screen.reset();
    }

    // 2. Bolus value with near-cap 1h warning
    {
        resetScreen();
        hmi_ui::BolusScreen screen{};
        screen.create(lv_screen_active(), makeSafetyState(10.0f, 16.5f, 20.0f), {});
        screen.setValueUnits(3.25f);
        lv_group_set_editing(lv_group_get_default(), false);
        lv_group_focus_obj(screen.nextButton());
        renderCurrentScreenToPpm("02_bolus_value");
        EXPECT_GT(countNonBlackSafetyPixels(), 500U);
        screen.reset();
    }

    // 3. Hold-to-confirm Bolus (0%)
    {
        resetScreen();
        hmi_ui::HoldConfirmScreen screen{};
        hmi_ui::HoldConfirmConfig cfg{"Bolus 3.25 U", "Hold ENTER 1.5s to deliver", hmi_ui::HoldConfirmTone::NORMAL,
                                      1500U};
        screen.create(lv_screen_active(), cfg, {});
        renderCurrentScreenToPpm("03_hold_bolus_idle");
        EXPECT_GT(countNonBlackSafetyPixels(), 500U);
        screen.reset();
    }

    // 4. Hold-to-confirm Bolus (65% fill)
    {
        resetScreen();
        hmi_ui::HoldConfirmScreen screen{};
        hmi_ui::HoldConfirmConfig cfg{"Bolus 3.25 U", "Hold ENTER 1.5s to deliver", hmi_ui::HoldConfirmTone::NORMAL,
                                      1500U};
        screen.create(lv_screen_active(), cfg, {});
        screen.setPreviewProgress(65);
        renderCurrentScreenToPpm("04_hold_bolus_progress");
        EXPECT_GT(countNonBlackSafetyPixels(), 500U);
        screen.reset();
    }

    // 5. Hold-to-confirm Prime warning
    {
        resetScreen();
        hmi_ui::HoldConfirmScreen screen{};
        hmi_ui::HoldConfirmConfig cfg{"Prime Pump", "Disconnect infusion set!", hmi_ui::HoldConfirmTone::WARNING,
                                      1500U};
        screen.create(lv_screen_active(), cfg, {});
        screen.setPreviewProgress(40);
        renderCurrentScreenToPpm("05_hold_prime_warning");
        EXPECT_GT(countNonBlackSafetyPixels(), 500U);
        screen.reset();
    }

    // 6. Hold-to-confirm Storage Fault Reset
    {
        resetScreen();
        hmi_ui::HoldConfirmScreen screen{};
        hmi_ui::HoldConfirmConfig cfg{"Reset Storage Fault", "Clears fault lockout & history",
                                      hmi_ui::HoldConfirmTone::DANGER, 1500U};
        screen.create(lv_screen_active(), cfg, {});
        screen.setPreviewProgress(50);
        renderCurrentScreenToPpm("06_hold_storage_reset");
        EXPECT_GT(countNonBlackSafetyPixels(), 500U);
        screen.reset();
    }

    // 7. Critical Alarm Overlay
    {
        resetScreen();
        hmi_ui::AlarmOverlay overlay{};
        hmi_ui::AlarmOverlayContent c{AlarmSeverity::CRITICAL, "Occlusion", "Check tubing & site", "1/3", "Ack"};
        overlay.show(lv_screen_active(), nullptr, c, {});
        renderCurrentScreenToPpm("07_alarm_critical");
        EXPECT_GT(countNonBlackSafetyPixels(), 500U);
        overlay.close();
    }

    // 8. Warning Alarm Overlay
    {
        resetScreen();
        hmi_ui::AlarmOverlay overlay{};
        hmi_ui::AlarmOverlayContent c{AlarmSeverity::WARNING, "Check Clock", "Menu > Alerts", nullptr, "Ack"};
        overlay.show(lv_screen_active(), nullptr, c, {});
        renderCurrentScreenToPpm("08_alarm_warning");
        EXPECT_GT(countNonBlackSafetyPixels(), 500U);
        overlay.close();
    }

    // 9. Info Alarm Overlay
    {
        resetScreen();
        hmi_ui::AlarmOverlay overlay{};
        hmi_ui::AlarmOverlayContent c{AlarmSeverity::INFO, "TBR Ended", "Scheduled basal active", nullptr, "Ack"};
        overlay.show(lv_screen_active(), nullptr, c, {});
        renderCurrentScreenToPpm("09_alarm_info");
        EXPECT_GT(countNonBlackSafetyPixels(), 500U);
        overlay.close();
    }

    // 10. Safety Rejection Overlay (USB)
    {
        resetScreen();
        hmi_ui::AlarmOverlay overlay{};
        const RejectionMessage msg = hmi_policy::getRejectionMessage(SafetyRejectReason::USB_WEAR_INTERLOCK);
        hmi_ui::AlarmOverlayContent c{AlarmSeverity::WARNING, msg.title, msg.detail, nullptr, "OK"};
        overlay.show(lv_screen_active(), nullptr, c, {});
        renderCurrentScreenToPpm("10_rejection_usb");
        EXPECT_GT(countNonBlackSafetyPixels(), 500U);
        overlay.close();
    }

    // 11. Partial Bolus Stopped Summary Overlay
    {
        resetScreen();
        hmi_ui::AlarmOverlay overlay{};
        hmi_ui::AlarmOverlayContent c{AlarmSeverity::WARNING, "Bolus Stopped", "Delivered 1.25 / 3.00 U", "STOP", "OK"};
        overlay.show(lv_screen_active(), nullptr, c, {});
        renderCurrentScreenToPpm("11_bolus_stopped");
        EXPECT_GT(countNonBlackSafetyPixels(), 500U);
        overlay.close();
    }

    // 12. Stop Bolus Confirm/Cancel Dialog
    {
        resetScreen();
        hmi_ui::AlarmOverlay overlay{};
        hmi_ui::AlarmOverlayContent c{
            AlarmSeverity::CRITICAL, "Stop Bolus?", "Delivered 1.25 / 3.00 U", nullptr, "Stop", "Cancel"};
        overlay.show(lv_screen_active(), nullptr, c, {});
        renderCurrentScreenToPpm("12_stop_bolus_confirm");
        EXPECT_GT(countNonBlackSafetyPixels(), 500U);
        overlay.close();
    }
}
#endif // LV_USE_SNAPSHOT
