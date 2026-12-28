#include "VfbEncoderHarness.h"
#include <AlarmOverlay.h>
#include <HoldConfirmScreen.h>
#include <SafetyLimitsScreen.h>
#include <SettingsScreen.h>
#include <StatusScreen.h>
#include <TimeScreen.h>
#include <UiTheme.h>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <gtest/gtest.h>
#include <lvgl.h>
#include <sys/stat.h>

namespace
{
    using hmi_test::VfbEncoderHarness;

    constexpr int32_t W = hmi_ui::DISPLAY_WIDTH;
    constexpr int32_t H = hmi_ui::DISPLAY_HEIGHT;

    void ensureLvglInitialized()
    {
        if (lv_display_get_default() == nullptr)
        {
            lv_init();
            static std::array<uint16_t, static_cast<size_t>(W * H)> drawBuf{};
            lv_display_t *disp = lv_display_create(W, H);
            lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
            lv_display_set_buffers(disp, drawBuf.data(), nullptr, sizeof(drawBuf), LV_DISPLAY_RENDER_MODE_PARTIAL);
            lv_display_set_flush_cb(disp,
                                    [](lv_display_t *d, const lv_area_t *, uint8_t *) { lv_display_flush_ready(d); });
            lv_group_set_default(lv_group_create());
        }
        lv_obj_clean(lv_screen_active());
    }

#if LV_USE_SNAPSHOT
    std::array<uint16_t, static_cast<size_t>(W *H)> sPr4Fb{};

    void renderPr4ScreenToPpm(const char *name)
    {
        lv_obj_update_layout(lv_screen_active());
        lv_refr_now(lv_display_get_default());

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
                sPr4Fb[static_cast<size_t>(y * W + x)] = pixels[x];
            }
            rowPtr += snap->header.stride;
        }
        lv_draw_buf_destroy(snap);

        const char *outDir = std::getenv("HMI_VFB_PR4_OUT_DIR");
        if (outDir == nullptr || outDir[0] == '\0')
        {
            outDir = "/tmp/insubox_hmi_vfb_pr4";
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
        for (uint16_t rgb565 : sPr4Fb)
        {
            const uint8_t r = static_cast<uint8_t>(((rgb565 >> 11) & 0x1FU) * 255U / 31U);
            const uint8_t g = static_cast<uint8_t>(((rgb565 >> 5) & 0x3FU) * 255U / 63U);
            const uint8_t b = static_cast<uint8_t>((rgb565 & 0x1FU) * 255U / 31U);
            const uint8_t rgb[3] = {r, g, b};
            std::fwrite(rgb, 1, 3, f);
        }
        std::fclose(f);
    }

    size_t countNonBlackPr4Pixels()
    {
        size_t count = 0U;
        for (uint16_t px : sPr4Fb)
        {
            if (px != 0U)
            {
                ++count;
            }
        }
        return count;
    }
#endif // LV_USE_SNAPSHOT

    HmiState makePr4State()
    {
        HmiState st{};
        st.hasPumpState = true;
        st.hasTherapySnapshot = true;
        st.pump.activeMode = PumpActiveMode::IDLE;
        st.pump.reservoirAttached = true;
        st.pump.reservoirLevelKnown = true;
        st.pump.reservoirLevelUnits = 142.5f;
        st.pump.primed = true;
        st.pump.deliveryReady = true;
        st.pump.deliveredLastHourUnits = 4.35f;
        st.pump.safetyLimits = SafetyLimits::defaultsFor(PatientType::ADULT);
        st.pump.basalProfile.segmentCount = 2U;
        st.pump.basalProfile.segments[0] = BasalSegment{0U, 0.75f};
        st.pump.basalProfile.segments[1] = BasalSegment{360U, 1.05f};
        st.hasBatteryState = true;
        st.battery.socPercent = 84U;
        st.battery.voltageMv = 3980U;
        st.displayTimeoutSec = 30U;
        st.pump.timeZone.source = TimeZoneSource::OTHER;
        return st;
    }
} // namespace

TEST(SettingsLimitsUxVfbTest, SafetyLimitsLoweringUsesClickConfirmAndAutoClampsToChildTier)
{
    // Arrange
    ensureLvglInitialized();
    VfbEncoderHarness input{};
    input.init(lv_group_get_default());

    struct Ctx
    {
        int saveCount{0};
        int holdConfirmCount{0};
        SafetyLimits saved{};
    } ctx{};

    hmi_ui::SafetyLimitsScreenCallbacks cb{};
    cb.userData = &ctx;
    cb.onSaveLimits = [](void *u, const SafetyLimits &limits) {
        auto *c = static_cast<Ctx *>(u);
        ++c->saveCount;
        c->saved = limits;
    };
    cb.onRequestHoldConfirm = [](void *u, const SafetyLimits &limits) {
        auto *c = static_cast<Ctx *>(u);
        ++c->holdConfirmCount;
        c->saved = limits;
    };

    hmi_ui::SafetyLimitsScreen screen{};
    screen.create(lv_screen_active(), makePr4State(), cb);

    // Act — open Profile (focused by default), move to Child (UP from Adult), click Child
    input.clickEnter();
    ASSERT_EQ(screen.viewMode(), hmi_ui::SafetyLimitsScreen::ViewMode::EDIT_PATIENT_TYPE);
    input.pressUp();
    input.clickEnter();

    // Assert — returned to OVERVIEW, limits auto-clamped to Child ceilings (5 U / 2 U/h / 7 U)
    ASSERT_EQ(screen.viewMode(), hmi_ui::SafetyLimitsScreen::ViewMode::OVERVIEW);
    EXPECT_EQ(screen.draft().patientType, PatientType::CHILD);
    EXPECT_FLOAT_EQ(screen.draft().maxSingleBolusUnits, 5.0f);
    EXPECT_FLOAT_EQ(screen.draft().maxBasalRateUph, 2.0f);
    EXPECT_FLOAT_EQ(screen.draft().maxHourlyDeliveryUnits, 7.0f);

    // Act — Save Limits is focused by default when dirty; click opens click-to-confirm, then click Save
    input.clickEnter();
    ASSERT_EQ(screen.viewMode(), hmi_ui::SafetyLimitsScreen::ViewMode::CONFIRM_SAVE);
    input.clickEnter();

    // Assert — click-to-confirm saved without hold-to-confirm
    EXPECT_EQ(ctx.saveCount, 1);
    EXPECT_EQ(ctx.holdConfirmCount, 0);
    EXPECT_EQ(ctx.saved.patientType, PatientType::CHILD);

    screen.reset();
    input.cleanup();
}

TEST(SettingsLimitsUxVfbTest, SafetyLimitsRaisingTierRequestsHoldToConfirm)
{
    // Arrange
    ensureLvglInitialized();
    VfbEncoderHarness input{};
    input.init(lv_group_get_default());

    struct Ctx
    {
        int saveCount{0};
        int holdConfirmCount{0};
        SafetyLimits requested{};
    } ctx{};

    hmi_ui::SafetyLimitsScreenCallbacks cb{};
    cb.userData = &ctx;
    cb.onSaveLimits = [](void *u, const SafetyLimits &) { ++static_cast<Ctx *>(u)->saveCount; };
    cb.onRequestHoldConfirm = [](void *u, const SafetyLimits &limits) {
        auto *c = static_cast<Ctx *>(u);
        ++c->holdConfirmCount;
        c->requested = limits;
    };

    hmi_ui::SafetyLimitsScreen screen{};
    screen.create(lv_screen_active(), makePr4State(), cb);

    // Act — open Profile, move DOWN from Adult to Insulin Res., click to select
    input.clickEnter();
    ASSERT_EQ(screen.viewMode(), hmi_ui::SafetyLimitsScreen::ViewMode::EDIT_PATIENT_TYPE);
    input.pressDown();
    input.clickEnter();
    ASSERT_EQ(screen.viewMode(), hmi_ui::SafetyLimitsScreen::ViewMode::OVERVIEW);
    EXPECT_EQ(screen.draft().patientType, PatientType::INSULIN_RESISTANT);

    // Act — click Save Limits (focused by default when dirty)
    input.clickEnter();

    // Assert — raising tier triggers hold-to-confirm instead of direct click-save
    EXPECT_EQ(ctx.saveCount, 0);
    EXPECT_EQ(ctx.holdConfirmCount, 1);
    EXPECT_EQ(ctx.requested.patientType, PatientType::INSULIN_RESISTANT);

    // Act — external pump snapshot updates baseline limits while draft is dirty -> invalidates draft
    HmiState updated = makePr4State();
    updated.pump.safetyLimits = SafetyLimits::defaultsFor(PatientType::CHILD);
    screen.onStateUpdated(updated, false);
    EXPECT_TRUE(screen.hasBaseline());
    EXPECT_FALSE(screen.isDirty());
    EXPECT_EQ(screen.draft().patientType, PatientType::CHILD);

    screen.reset();

    // Act — opening without a full therapy snapshot (even with partial PumpStatus) blocks editing
    HmiState partial{};
    partial.hasPumpState = true;
    partial.hasTherapySnapshot = false;
    int closeCount = 0;
    cb.onClose = [](void *u) { ++(*static_cast<int *>(u)); };
    cb.userData = &closeCount;
    screen.create(lv_screen_active(), partial, cb);
    EXPECT_FALSE(screen.hasBaseline());
    EXPECT_FALSE(screen.isDirty());
    input.clickEnter(); // Back button focused -> closes without editing/saving
    EXPECT_EQ(closeCount, 1);

    screen.reset();
    input.cleanup();
}

TEST(SettingsLimitsUxVfbTest, SettingsMenuClickThrough)
{
    // Arrange
    ensureLvglInitialized();
    VfbEncoderHarness input{};
    input.init(lv_group_get_default());

    struct Ctx
    {
        int openPairPhoneCount{0};
        int openTimeCount{0};
        int dfuCount{0};
        int chimeCount{0};
        bool lastMuted{false};
        int timeoutCount{0};
        uint16_t lastTimeout{0U};
    } ctx{};

    hmi_ui::SettingsScreenCallbacks cb{};
    cb.userData = &ctx;
    cb.onOpenPairPhone = [](void *u) { ++static_cast<Ctx *>(u)->openPairPhoneCount; };
    cb.onOpenTime = [](void *u) { ++static_cast<Ctx *>(u)->openTimeCount; };
    cb.onEnterUpdateMode = [](void *u) { ++static_cast<Ctx *>(u)->dfuCount; };
    cb.onSetHmiChimesMuted = [](void *u, bool m) {
        auto *c = static_cast<Ctx *>(u);
        ++c->chimeCount;
        c->lastMuted = m;
    };
    cb.onSetDisplayTimeout = [](void *u, uint16_t s) {
        auto *c = static_cast<Ctx *>(u);
        ++c->timeoutCount;
        c->lastTimeout = s;
    };

    HmiState st = makePr4State();
    hmi_ui::SettingsScreen screen{};
    screen.create(lv_screen_active(), st, cb);

    // Act 1 — open Phone Pairing (focused by default), then Time & Time Zone (1x DOWN)
    input.clickEnter();
    EXPECT_EQ(ctx.openPairPhoneCount, 1);
    input.pressDown();
    input.clickEnter();
    EXPECT_EQ(ctx.openTimeCount, 1);

    // Act 2 — navigate to Sounds (1x DOWN from Time & Time Zone) and toggle mute
    input.pressDown();
    input.clickEnter();
    EXPECT_EQ(ctx.chimeCount, 1);
    EXPECT_TRUE(ctx.lastMuted);

    // Act 3 — navigate to Screen Timeout (1x DOWN), open, move DOWN from 30s to 60s, click
    input.pressDown();
    input.clickEnter();
    ASSERT_EQ(screen.viewMode(), hmi_ui::SettingsScreen::ViewMode::DISPLAY_TIMEOUT);
    input.pressDown();
    input.clickEnter();
    EXPECT_EQ(ctx.timeoutCount, 1);
    EXPECT_EQ(ctx.lastTimeout, 60U);
    ASSERT_EQ(screen.viewMode(), hmi_ui::SettingsScreen::ViewMode::MENU);

    // Act 4 — navigate to Software Update (4x DOWN from Phone Pairing), click Start
    input.pressDown(4);
    input.clickEnter();
    ASSERT_EQ(screen.viewMode(), hmi_ui::SettingsScreen::ViewMode::USB_DFU_CONFIRM);
    input.clickEnter();
    ASSERT_EQ(screen.viewMode(), hmi_ui::SettingsScreen::ViewMode::USB_DFU_STATUS);
    EXPECT_EQ(ctx.dfuCount, 1);

    // Act 5 — simulate UpdateModeStatusEvent rejection then activation underneath an open AlarmOverlay
    st.updateModeActive = false;
    st.updateModeRejected = true;
    st.updateModeSequence = 1U;
    screen.updateState(st, false);

    hmi_ui::AlarmOverlay overlay{};
    hmi_ui::AlarmOverlayContent alarm{};
    alarm.severity = AlarmSeverity::CRITICAL;
    alarm.title = "Occlusion";
    alarm.detail = "Check infusion set";
    alarm.buttonText = "Ack";
    overlay.show(lv_screen_active(), input.indev(), alarm, {});
    const int32_t screenIdxBefore = lv_obj_get_index(screen.root());

    st.updateModeActive = true;
    st.updateModeRejected = false;
    st.updateModeSequence = 2U;
    screen.updateState(st, true);
    EXPECT_EQ(lv_obj_get_index(screen.root()), screenIdxBefore);
    EXPECT_LT(lv_obj_get_index(screen.root()), static_cast<int32_t>(lv_obj_get_child_count(lv_screen_active())) - 1);

    // Combined {active=true, rejected=true} shutdown-failure state must also render cleanly without clobbering overlay
    st.updateModeActive = true;
    st.updateModeRejected = true;
    st.updateModeSequence = 3U;
    screen.updateState(st, true);
    EXPECT_EQ(lv_obj_get_index(screen.root()), screenIdxBefore);

    overlay.close();
    screen.reset();

    // Act 6 — when updateModeSupported is false, Software Update shows "Not supported" and does not dispatch DFU
    HmiState noDfu = makePr4State();
    noDfu.updateModeSupported = false;
    screen.create(lv_screen_active(), noDfu, cb);
    input.pressDown(4);
    input.clickEnter();
    ASSERT_EQ(screen.viewMode(), hmi_ui::SettingsScreen::ViewMode::USB_DFU_CONFIRM);
    input.clickEnter(); // Back button is focused; must return to MENU without calling onEnterUpdateMode
    EXPECT_EQ(screen.viewMode(), hmi_ui::SettingsScreen::ViewMode::MENU);
    EXPECT_EQ(ctx.dfuCount, 1);

    screen.reset();
    input.cleanup();
}

#if !LV_USE_SNAPSHOT
TEST(SettingsLimitsUxVfbTest, Pr4ScreensStayWithinAppLvglHeapBudgetWithAlarmOverlay)
{
    // Arrange — verify PR 4 screens (including 5-spinbox Date/Time + AlarmOverlay) stay well below 32 KiB pool
    ensureLvglInitialized();
    VfbEncoderHarness input{};
    input.init(lv_group_get_default());

    const HmiState st = makePr4State();

    // 1. SafetyLimitsScreen + AlarmOverlay
    {
        hmi_ui::SafetyLimitsScreen screen{};
        screen.create(lv_screen_active(), st, {});
        lv_refr_now(lv_display_get_default());
        hmi_ui::AlarmOverlay overlay{};
        hmi_ui::AlarmOverlayContent alarm{};
        alarm.severity = AlarmSeverity::CRITICAL;
        alarm.title = "Occlusion";
        alarm.detail = "Check infusion set";
        alarm.buttonText = "Ack";
        overlay.show(lv_screen_active(), input.indev(), alarm, {});
        lv_refr_now(lv_display_get_default());
        overlay.close();
        screen.reset();
        lv_obj_clean(lv_screen_active());
    }

    // 2. StatusScreen + AlarmOverlay
    {
        hmi_ui::StatusScreen screen{};
        screen.create(lv_screen_active(), st, {});
        lv_refr_now(lv_display_get_default());
        screen.reset();
        lv_obj_clean(lv_screen_active());
    }

    // 3. TimeScreen DATE_TIME (5 spinboxes) + AlarmOverlay
    {
        hmi_ui::TimeScreen screen{};
        screen.create(lv_screen_active(), st, 1767268800, {}, hmi_ui::TimeScreen::ViewMode::DATE_TIME);
        lv_refr_now(lv_display_get_default());

        hmi_ui::AlarmOverlay overlay{};
        hmi_ui::AlarmOverlayContent alarm{};
        alarm.severity = AlarmSeverity::CRITICAL;
        alarm.title = "Occlusion";
        alarm.detail = "Check infusion set";
        alarm.buttonText = "Ack";
        overlay.show(lv_screen_active(), input.indev(), alarm, {});
        lv_refr_now(lv_display_get_default());

        lv_mem_monitor_t mon{};
        lv_mem_monitor(&mon);
        EXPECT_GT(mon.max_used, 0U);
        EXPECT_LE(mon.max_used, 28672U) << "PR 4 LVGL peak heap exceeded 28 KiB ceiling (max_used=" << mon.max_used
                                        << ")";

        overlay.close();
        screen.reset();
        lv_obj_clean(lv_screen_active());
    }

    input.cleanup();
}
#endif // !LV_USE_SNAPSHOT

#if LV_USE_SNAPSHOT
TEST(SettingsLimitsUxVfbTest, RenderPr4ContactSheetFrames)
{
    VfbEncoderHarness input{};
    HmiState st = makePr4State();

    // 1. Safety Limits Overview
    {
        ensureLvglInitialized();
        hmi_ui::SafetyLimitsScreen screen{};
        screen.create(lv_screen_active(), st, {});
        renderPr4ScreenToPpm("01_limits_overview");
        EXPECT_GT(countNonBlackPr4Pixels(), 500U);
        screen.reset();
    }

    // 2. Patient Profile Selection
    {
        ensureLvglInitialized();
        input.init(lv_group_get_default());
        hmi_ui::SafetyLimitsScreen screen{};
        screen.create(lv_screen_active(), st, {});
        input.clickEnter();
        renderPr4ScreenToPpm("02_limits_patient_type");
        EXPECT_GT(countNonBlackPr4Pixels(), 500U);
        screen.reset();
        input.cleanup();
    }

    // 3. Edit Max Bolus Spinbox
    {
        ensureLvglInitialized();
        input.init(lv_group_get_default());
        hmi_ui::SafetyLimitsScreen screen{};
        screen.create(lv_screen_active(), st, {});
        input.pressDown();
        input.clickEnter();
        renderPr4ScreenToPpm("03_limits_edit_bolus");
        EXPECT_GT(countNonBlackPr4Pixels(), 500U);
        screen.reset();
        input.cleanup();
    }

    // 4. Raise Limits 1.5s Hold-to-Confirm
    {
        ensureLvglInitialized();
        hmi_ui::HoldConfirmConfig cfg{};
        cfg.title = "Raise Safety Limits?";
        cfg.subtitle = "Insulin Res. B:25.0 R:12.0 1h:37.0";
        cfg.tone = hmi_ui::HoldConfirmTone::WARNING;
        hmi_ui::HoldConfirmScreen screen{};
        screen.create(lv_screen_active(), cfg, {});
        renderPr4ScreenToPpm("04_limits_hold_confirm");
        EXPECT_GT(countNonBlackPr4Pixels(), 500U);
        screen.reset();
    }

    // 4b. Lower Limits Click-to-Confirm
    {
        ensureLvglInitialized();
        input.init(lv_group_get_default());
        hmi_ui::SafetyLimitsScreen screen{};
        screen.create(lv_screen_active(), st, {});
        input.clickEnter(); // Profile -> EDIT_PATIENT_TYPE (focused on Adult)
        input.pressUp();    // Child
        input.clickEnter(); // Back to OVERVIEW (focused on Save Limits)
        input.clickEnter(); // CONFIRM_SAVE
        renderPr4ScreenToPpm("04b_limits_confirm_lower");
        EXPECT_GT(countNonBlackPr4Pixels(), 500U);
        screen.reset();
        input.cleanup();
    }

    // 5. Status / History Screen
    {
        ensureLvglInitialized();
        hmi_ui::StatusScreen screen{};
        screen.create(lv_screen_active(), st, {});
        renderPr4ScreenToPpm("05_status_summary");
        EXPECT_GT(countNonBlackPr4Pixels(), 500U);
        screen.reset();
    }

    // 6. Settings Menu
    {
        ensureLvglInitialized();
        hmi_ui::SettingsScreen screen{};
        screen.create(lv_screen_active(), st, {});
        renderPr4ScreenToPpm("06_settings_menu");
        EXPECT_GT(countNonBlackPr4Pixels(), 500U);
        screen.reset();
    }

    // 7. Local date & time
    {
        ensureLvglInitialized();
        hmi_ui::TimeScreen screen{};
        screen.create(lv_screen_active(), st, 1767268800, {}, hmi_ui::TimeScreen::ViewMode::DATE_TIME);
        renderPr4ScreenToPpm("07_settings_datetime");
        EXPECT_GT(countNonBlackPr4Pixels(), 500U);
        screen.reset();
    }

    // 7b. The other time pages
    {
        using View = hmi_ui::TimeScreen::ViewMode;
        struct Page
        {
            View view;
            const char *name;
        };
        constexpr std::array<Page, 4> PAGES = {{{View::MENU, "12_time_menu"},
                                                {View::REGION, "13_time_region"},
                                                {View::OFFSET, "14_time_offset"},
                                                {View::PHONE_ZONE, "15_time_phone_zone"}}};
        HmiState traveling = st;
        traveling.pump.waitingPhoneZone = PhoneTimeZone{60, 0};
        for (const Page &page : PAGES)
        {
            ensureLvglInitialized();
            input.init(lv_group_get_default());
            hmi_ui::TimeScreen screen{};
            screen.create(lv_screen_active(), traveling, 1767268800, {}, page.view);
            renderPr4ScreenToPpm(page.name);
            EXPECT_GT(countNonBlackPr4Pixels(), 500U);
            if (page.view == View::REGION)
            {
                input.clickEnter();
                input.pressDown(11);
                renderPr4ScreenToPpm("16_time_place");
            }
            screen.reset();
            input.cleanup();
        }
    }

    // 8. Software Update — Confirm
    {
        ensureLvglInitialized();
        input.init(lv_group_get_default());
        hmi_ui::SettingsScreen screen{};
        screen.create(lv_screen_active(), st, {});
        input.pressDown(4);
        input.clickEnter(); // USB_DFU_CONFIRM
        renderPr4ScreenToPpm("08_settings_usb_dfu_confirm");
        EXPECT_GT(countNonBlackPr4Pixels(), 500U);
        screen.reset();
        input.cleanup();
    }

    // 9. Software Update — Ready
    {
        ensureLvglInitialized();
        input.init(lv_group_get_default());
        HmiState dfuReady = st;
        dfuReady.pump.usbConnected = true;
        dfuReady.pump.deliveryReady = false;
        hmi_ui::SettingsScreen screen{};
        screen.create(lv_screen_active(), dfuReady, {});
        input.pressDown(4);
        input.clickEnter(); // USB_DFU_CONFIRM
        input.clickEnter(); // Start -> USB_DFU_STATUS
        dfuReady.updateModeActive = true;
        dfuReady.updateModeRejected = false;
        dfuReady.updateModeSequence = 1U;
        screen.updateState(dfuReady, false);
        renderPr4ScreenToPpm("09_settings_usb_dfu_ready");
        EXPECT_GT(countNonBlackPr4Pixels(), 500U);
        screen.reset();
        input.cleanup();
    }

    // 10. Software Update — Rejected
    {
        ensureLvglInitialized();
        input.init(lv_group_get_default());
        HmiState dfuRej = st;
        dfuRej.pump.usbConnected = false;
        dfuRej.pump.deliveryReady = true;
        hmi_ui::SettingsScreen screen{};
        screen.create(lv_screen_active(), dfuRej, {});
        input.pressDown(4);
        input.clickEnter(); // USB_DFU_CONFIRM
        input.clickEnter(); // Start -> USB_DFU_STATUS
        dfuRej.updateModeActive = false;
        dfuRej.updateModeRejected = true;
        dfuRej.updateModeSequence = 1U;
        screen.updateState(dfuRej, false);
        renderPr4ScreenToPpm("10_settings_usb_dfu_rejected");
        EXPECT_GT(countNonBlackPr4Pixels(), 500U);
        screen.reset();
        input.cleanup();
    }

    // 11. Software Update — Stop Failed ({active=true, rejected=true})
    {
        ensureLvglInitialized();
        input.init(lv_group_get_default());
        HmiState dfuStopFail = st;
        dfuStopFail.pump.usbConnected = true;
        dfuStopFail.pump.deliveryReady = false;
        hmi_ui::SettingsScreen screen{};
        screen.create(lv_screen_active(), dfuStopFail, {});
        input.pressDown(4);
        input.clickEnter(); // USB_DFU_CONFIRM
        input.clickEnter(); // Start -> USB_DFU_STATUS
        dfuStopFail.updateModeActive = true;
        dfuStopFail.updateModeRejected = true;
        dfuStopFail.updateModeSequence = 1U;
        screen.updateState(dfuStopFail, false);
        renderPr4ScreenToPpm("11_settings_usb_dfu_stop_failed");
        EXPECT_GT(countNonBlackPr4Pixels(), 500U);
        screen.reset();
        input.cleanup();
    }

    lv_obj_clean(lv_screen_active());
}
#endif // LV_USE_SNAPSHOT
