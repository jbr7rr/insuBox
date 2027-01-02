#include "VfbEncoderHarness.h"
#include <AlarmOverlay.h>
#include <BasalEditorScreen.h>
#include <TbrScreen.h>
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
    std::array<uint16_t, static_cast<size_t>(W *H)> sTherapyFb{};

    void renderTherapyScreenToPpm(const char *name)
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
                sTherapyFb[static_cast<size_t>(y * W + x)] = pixels[x];
            }
            rowPtr += snap->header.stride;
        }
        lv_draw_buf_destroy(snap);

        const char *outDir = std::getenv("HMI_VFB_PR3_OUT_DIR");
        if (outDir == nullptr || outDir[0] == '\0')
        {
            outDir = "/tmp/insubox_hmi_vfb_pr3";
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
        for (uint16_t rgb565 : sTherapyFb)
        {
            const uint8_t r = static_cast<uint8_t>(((rgb565 >> 11) & 0x1FU) * 255U / 31U);
            const uint8_t g = static_cast<uint8_t>(((rgb565 >> 5) & 0x3FU) * 255U / 63U);
            const uint8_t b = static_cast<uint8_t>((rgb565 & 0x1FU) * 255U / 31U);
            const uint8_t rgb[3] = {r, g, b};
            std::fwrite(rgb, 1, 3, f);
        }
        std::fclose(f);
    }

    size_t countNonBlackTherapyPixels()
    {
        size_t count = 0U;
        for (uint16_t px : sTherapyFb)
        {
            if (px != 0U)
            {
                ++count;
            }
        }
        return count;
    }
#endif // LV_USE_SNAPSHOT

    BasalProfile makeDefaultTherapyProfile()
    {
        BasalProfile profile{};
        profile.segmentCount = 3U;
        profile.segments[0] = BasalSegment{0U, 0.65f};
        profile.segments[1] = BasalSegment{360U, 0.90f};
        profile.segments[2] = BasalSegment{1080U, 0.75f};
        return profile;
    }

    HmiState makeTherapyState(bool activeTbr = false)
    {
        HmiState st{};
        st.pump.timeZone.source = TimeZoneSource::OTHER; // UTC
        st.hasPumpState = true;
        st.pump.safetyLimits.maxBasalRateUph = 5.0f;
        st.pump.scheduledBasalRateUph = 0.85f;
        st.pump.effectiveBasalRateUph = activeTbr ? 1.50f : 0.85f;
        st.pump.totalDailyBasalUnits = makeDefaultTherapyProfile().totalDailyUnits();
        if (activeTbr)
        {
            st.pump.activeTbr.active = true;
            st.pump.activeTbr.rateUph = 1.50f;
            st.pump.activeTbr.startTimestamp = 1700000000;
            st.pump.activeTbr.endTimestamp = 1700000000 + (105 * 60); // 1h 45m remaining
        }
        return st;
    }
} // namespace

TEST(TherapyUxVfbTest, encoderClickThrough_TbrStart_Should_AdjustRateDurationAndClickConfirm)
{
    // Arrange
    ensureLvglInitialized();
    hmi_test::VfbEncoderHarness encoder{};
    encoder.init(lv_group_get_default());

    float startedRate = -1.0f;
    uint16_t startedDur = 0U;
    struct Ctx
    {
        float *rate;
        uint16_t *dur;
    } ctx{&startedRate, &startedDur};

    hmi_ui::TbrScreenCallbacks cbs{};
    cbs.userData = &ctx;
    cbs.onStartTbr = [](void *ud, float rate, uint16_t dur) {
        auto *c = static_cast<Ctx *>(ud);
        *(c->rate) = rate;
        *(c->dur) = dur;
    };

    hmi_ui::TbrScreen screen{};
    screen.create(lv_screen_active(), makeTherapyState(false), 1700000000, cbs);
    ASSERT_EQ(screen.viewMode(), hmi_ui::TbrScreen::ViewMode::EDIT);
    EXPECT_NEAR(screen.selectedRateUph(), 0.85f, 0.001f);
    EXPECT_EQ(screen.selectedDurationMinutes(), 60U);

    // Act — increment 1.00 U/h digit by 1 -> 1.85 U/h, exit edit mode, step to duration roller
    encoder.pressUp(1);
    EXPECT_NEAR(screen.selectedRateUph(), 1.85f, 0.001f);
    encoder.longPressEnter();
    encoder.pressDown(1); // focus duration roller
    encoder.clickEnter(); // enter roller edit mode
    encoder.pressUp(2);   // 60m -> 75m -> 90m
    encoder.clickEnter(); // confirm roller value
    EXPECT_EQ(screen.selectedDurationMinutes(), 90U);

    // Act — step to Next, click -> CONFIRM_START, click focused Start -> dispatches onStartTbr
    encoder.pressDown(1);
    encoder.clickEnter();
    ASSERT_EQ(screen.viewMode(), hmi_ui::TbrScreen::ViewMode::CONFIRM_START);
    EXPECT_FLOAT_EQ(startedRate, -1.0f);

    encoder.clickEnter();

    // Assert
    EXPECT_NEAR(startedRate, 1.85f, 0.001f);
    EXPECT_EQ(startedDur, 90U);

    screen.reset();
    encoder.cleanup();
    lv_obj_clean(lv_screen_active());
}

TEST(TherapyUxVfbTest, encoderClickThrough_TbrActive_Should_SupportCancelConfirmAndReplace)
{
    // Arrange
    ensureLvglInitialized();
    hmi_test::VfbEncoderHarness encoder{};
    encoder.init(lv_group_get_default());

    int cancelCount = 0;
    hmi_ui::TbrScreenCallbacks cbs{};
    cbs.userData = &cancelCount;
    cbs.onCancelTbr = [](void *ud) { ++(*static_cast<int *>(ud)); };

    hmi_ui::TbrScreen screen{};
    screen.create(lv_screen_active(), makeTherapyState(true), 1700000000, cbs);
    ASSERT_EQ(screen.viewMode(), hmi_ui::TbrScreen::ViewMode::ACTIVE);

    // Act 1 — click Replace (step down from Cancel) -> opens EDIT view prefilled with active rate
    encoder.pressDown(1);
    encoder.clickEnter();
    ASSERT_EQ(screen.viewMode(), hmi_ui::TbrScreen::ViewMode::EDIT);
    EXPECT_NEAR(screen.selectedRateUph(), 1.50f, 0.001f);

    // Act 2 — click Cancel on EDIT -> returns to ACTIVE view
    lv_obj_send_event(screen.secondaryButton(), LV_EVENT_CLICKED, nullptr);
    ASSERT_EQ(screen.viewMode(), hmi_ui::TbrScreen::ViewMode::ACTIVE);

    // Act 3 — click focused Cancel -> CONFIRM_CANCEL -> click Stop TBR -> invokes onCancelTbr
    encoder.clickEnter();
    ASSERT_EQ(screen.viewMode(), hmi_ui::TbrScreen::ViewMode::CONFIRM_CANCEL);
    EXPECT_EQ(cancelCount, 0);
    encoder.clickEnter();

    // Assert
    EXPECT_EQ(cancelCount, 1);

    screen.reset();
    encoder.cleanup();
    lv_obj_clean(lv_screen_active());
}

TEST(TherapyUxVfbTest, basalEditor_Should_AddEditDeleteAndClickConfirmSave)
{
    // Arrange
    ensureLvglInitialized();
    hmi_test::VfbEncoderHarness encoder{};
    encoder.init(lv_group_get_default());

    BasalProfile savedProfile{};
    int saveCount = 0;
    uint8_t savedTemplate = 0U;
    uint32_t savedRevision = 0U;
    struct Ctx
    {
        BasalProfile *profile;
        int *count;
        uint8_t *templateNumber;
        uint32_t *revision;
    } ctx{&savedProfile, &saveCount, &savedTemplate, &savedRevision};

    hmi_ui::BasalEditorCallbacks cbs{};
    cbs.userData = &ctx;
    cbs.onSave = [](void *ud, const BasalProfile &p, uint8_t templateNumber, uint32_t revision) {
        auto *c = static_cast<Ctx *>(ud);
        *(c->profile) = p;
        *(c->templateNumber) = templateNumber;
        *(c->revision) = revision;
        ++(*(c->count));
    };

    HmiState state = makeTherapyState(false);
    state.pump.activeBasalTemplate = 2U;
    state.pump.basalTemplateRevision = 77U;
    hmi_ui::BasalEditorScreen screen{};
    screen.create(lv_screen_active(), state, makeDefaultTherapyProfile(), 2U, 77U, cbs);
    ASSERT_EQ(screen.viewMode(), hmi_ui::BasalEditorScreen::ViewMode::LIST);
    ASSERT_EQ(screen.draft().segmentCount(), 3U);

    // Act 1 — open segment 0: start hour is locked (no hourRoller, no deleteButton), bump rate +1.00 U/h -> 1.65 U/h
    screen.openEditSegment(0U);
    ASSERT_EQ(screen.viewMode(), hmi_ui::BasalEditorScreen::ViewMode::EDIT_SEGMENT);
    EXPECT_EQ(screen.hourRoller(), nullptr);
    EXPECT_EQ(screen.deleteButton(), nullptr);
    encoder.pressUp(1);
    lv_obj_send_event(screen.primaryButton(), LV_EVENT_CLICKED, nullptr);
    ASSERT_EQ(screen.viewMode(), hmi_ui::BasalEditorScreen::ViewMode::LIST);
    EXPECT_NEAR(screen.draft().segmentRateUph(0U), 1.65f, 0.001f);

    // Act 2 — add segment using suggested hour (12:00)
    screen.openAddSegment();
    ASSERT_EQ(screen.viewMode(), hmi_ui::BasalEditorScreen::ViewMode::EDIT_SEGMENT);
    ASSERT_NE(screen.hourRoller(), nullptr);
    lv_obj_send_event(screen.primaryButton(), LV_EVENT_CLICKED, nullptr);
    ASSERT_EQ(screen.viewMode(), hmi_ui::BasalEditorScreen::ViewMode::LIST);
    EXPECT_EQ(screen.draft().segmentCount(), 4U);

    // Act 3 — delete segment 2
    screen.openEditSegment(2U);
    ASSERT_NE(screen.deleteButton(), nullptr);
    lv_obj_send_event(screen.deleteButton(), LV_EVENT_CLICKED, nullptr);
    ASSERT_EQ(screen.viewMode(), hmi_ui::BasalEditorScreen::ViewMode::LIST);
    EXPECT_EQ(screen.draft().segmentCount(), 3U);

    // Act 4 — open Save confirmation and click Save
    screen.openConfirmSave();
    ASSERT_EQ(screen.viewMode(), hmi_ui::BasalEditorScreen::ViewMode::CONFIRM_SAVE);
    encoder.clickEnter();

    // Assert
    EXPECT_EQ(saveCount, 1);
    EXPECT_EQ(savedTemplate, 2U);
    EXPECT_EQ(savedRevision, 77U);
    EXPECT_EQ(savedProfile.segmentCount, 3U);
    EXPECT_NEAR(savedProfile.segments[0].rateUph, 1.65f, 0.001f);

    screen.reset();
    encoder.cleanup();
    lv_obj_clean(lv_screen_active());
}

TEST(TherapyUxVfbTest, basalEditor_Should_Fit23And24SegmentsAndAlarmOverlayWithinAppHeapBudget)
{
    // Arrange — exercise both 23 segments (coexisting Add + Prev + Next + Save) and 24 segments across every page
    ensureLvglInitialized();
    hmi_test::VfbEncoderHarness encoder{};
    encoder.init(lv_group_get_default());

    for (uint8_t segCount : {static_cast<uint8_t>(23U), static_cast<uint8_t>(24U)})
    {
        HmiState st = makeTherapyState(false);
        BasalProfile profile{};
        profile.segmentCount = segCount;
        for (uint8_t h = 0U; h < segCount; ++h)
        {
            profile.segments[h] = BasalSegment{static_cast<uint16_t>(h * 60U), 1.00f};
        }

        hmi_ui::BasalEditorScreen screen{};
        screen.create(lv_screen_active(), st, profile, 1U, 1U, {});
        const uint8_t pages = screen.pageCount();
        ASSERT_EQ(pages, 8U);

        // Act — render every page before and after opening a critical Occlusion overlay
        for (uint8_t page = 0U; page < pages; ++page)
        {
            EXPECT_EQ(screen.currentPage(), page);
            lv_obj_update_layout(lv_screen_active());
            lv_refr_now(lv_display_get_default());

            hmi_ui::AlarmOverlay overlay{};
            hmi_ui::AlarmOverlayContent alarm{AlarmSeverity::CRITICAL, "Occlusion", "Check tubing & site", nullptr,
                                              "Ack"};
            overlay.show(lv_screen_active(), encoder.indev(), alarm, {});
            ASSERT_TRUE(overlay.isOpen());
            lv_obj_update_layout(lv_screen_active());
            lv_refr_now(lv_display_get_default());
            overlay.close();

            if (page + 1U < pages)
            {
                ASSERT_NE(screen.nextPageButton(), nullptr);
                lv_obj_send_event(screen.nextPageButton(), LV_EVENT_CLICKED, nullptr);
            }
        }

        screen.reset();
        lv_obj_clean(lv_screen_active());
    }

    // Assert — verify absolute LVGL heap high-water mark stays well inside the 32 KiB app pool (no snapshots)
#if !LV_USE_SNAPSHOT && defined(CONFIG_SYS_HEAP_RUNTIME_STATS)
    lv_mem_monitor_t monPeak{};
    lv_mem_monitor(&monPeak);
    EXPECT_GT(monPeak.max_used, 0U);
    EXPECT_LE(monPeak.max_used, 28672U);
#endif

    encoder.cleanup();
    lv_obj_clean(lv_screen_active());
}

TEST(TherapyUxVfbTest, basalEditor_Should_DisplaySubHourProfileReadOnlyWithoutSaving)
{
    // Arrange
    ensureLvglInitialized();
    HmiState st = makeTherapyState(false);
    BasalProfile profile{};
    profile.segmentCount = 3U;
    profile.segments[0] = BasalSegment{0U, 1.0f};
    profile.segments[1] = BasalSegment{360U, 2.0f};
    profile.segments[2] = BasalSegment{390U, 0.5f};

    int saveCount = 0;
    hmi_ui::BasalEditorCallbacks cbs{};
    cbs.userData = &saveCount;
    cbs.onSave = [](void *ud, const BasalProfile &, uint8_t, uint32_t) { ++(*static_cast<int *>(ud)); };

    // Act
    hmi_ui::BasalEditorScreen screen{};
    screen.create(lv_screen_active(), st, profile, 1U, 1U, cbs);
    screen.openEditSegment(0U);
    screen.openAddSegment();
    screen.openConfirmSave();

    // Assert — stays read-only in LIST view, preserves all 3 segments and exact 15.75 U TDB
    EXPECT_TRUE(screen.draft().isReadOnly());
    EXPECT_EQ(screen.viewMode(), hmi_ui::BasalEditorScreen::ViewMode::LIST);
    EXPECT_EQ(screen.addButton(), nullptr);
    EXPECT_EQ(screen.saveButton(), nullptr);
    EXPECT_EQ(screen.draft().segmentCount(), 3U);
    EXPECT_NEAR(screen.draft().totalDailyBasalUnits(), 15.75f, 0.001f);
    EXPECT_EQ(saveCount, 0);

    screen.reset();
    lv_obj_clean(lv_screen_active());
}

TEST(TherapyUxVfbTest, tbrActive_Should_PreserveFocusAndKeepAlarmOverlayOnTopAcrossStateUpdates)
{
    // Arrange — Part A: focus Replace, refresh active TBR state, click ENTER -> must open EDIT (not CONFIRM_CANCEL)
    ensureLvglInitialized();
    hmi_test::VfbEncoderHarness encoder{};
    encoder.init(lv_group_get_default());

    HmiState activeState = makeTherapyState(true);
    hmi_ui::TbrScreen screen{};
    screen.create(lv_screen_active(), activeState, 1700000000, {});
    ASSERT_EQ(screen.viewMode(), hmi_ui::TbrScreen::ViewMode::ACTIVE);

    encoder.pressDown(1); // focus Replace
    screen.updateState(activeState, 1700000060, false);
    encoder.clickEnter();
    EXPECT_EQ(screen.viewMode(), hmi_ui::TbrScreen::ViewMode::EDIT);

    // Arrange — Part B: open critical AlarmOverlay over active TBR, refresh with same snapshot AND expired TBR
    lv_obj_send_event(screen.secondaryButton(), LV_EVENT_CLICKED, nullptr);
    ASSERT_EQ(screen.viewMode(), hmi_ui::TbrScreen::ViewMode::ACTIVE);

    int alarmDismissed = 0;
    hmi_ui::AlarmOverlay overlay{};
    hmi_ui::AlarmOverlayContent alarm{AlarmSeverity::CRITICAL, "Occlusion", "Check tubing & site", nullptr, "Ack"};
    hmi_ui::AlarmOverlayCallbacks alarmCbs{};
    alarmCbs.userData = &alarmDismissed;
    alarmCbs.onDismiss = [](void *ud) { ++(*static_cast<int *>(ud)); };
    overlay.show(lv_screen_active(), encoder.indev(), alarm, alarmCbs);
    ASSERT_TRUE(overlay.isOpen());

    const uint32_t rootIdxBefore = lv_obj_get_index(screen.root());
    const uint32_t topIdx = lv_obj_get_child_count(lv_screen_active()) - 1U;
    ASSERT_LT(rootIdxBefore, topIdx);

    // Act — same-snapshot update and TBR-expiry transition while modal is open
    screen.updateState(activeState, 1700000120, true);
    EXPECT_LT(lv_obj_get_index(screen.root()), lv_obj_get_child_count(lv_screen_active()) - 1U);

    HmiState expiredState = makeTherapyState(false);
    screen.updateState(expiredState, 1700010000, true);
    EXPECT_EQ(screen.viewMode(), hmi_ui::TbrScreen::ViewMode::EDIT);
    EXPECT_LT(lv_obj_get_index(screen.root()), lv_obj_get_child_count(lv_screen_active()) - 1U);

    // Assert — encoder click still acknowledges the top AlarmOverlay
    encoder.clickEnter();
    EXPECT_EQ(alarmDismissed, 1);
    EXPECT_FALSE(overlay.isOpen());

    screen.reset();
    encoder.cleanup();
    lv_obj_clean(lv_screen_active());
}

#if LV_USE_SNAPSHOT
TEST(TherapyUxVfbTest, renderPr3ContactSheetScreens)
{
    // 1. TBR Edit (rate + duration)
    {
        ensureLvglInitialized();
        hmi_ui::TbrScreen screen{};
        screen.create(lv_screen_active(), makeTherapyState(false), 1700000000, {});
        screen.setSelectedRateUph(1.50f);
        screen.setSelectedDurationMinutes(90U);
        renderTherapyScreenToPpm("01_tbr_edit");
        EXPECT_GT(countNonBlackTherapyPixels(), 500U);
        screen.reset();
    }

    // 2. TBR Click-to-Confirm Start
    {
        ensureLvglInitialized();
        hmi_ui::TbrScreen screen{};
        screen.create(lv_screen_active(), makeTherapyState(false), 1700000000, {});
        screen.setSelectedRateUph(1.50f);
        screen.setSelectedDurationMinutes(90U);
        lv_obj_send_event(screen.primaryButton(), LV_EVENT_CLICKED, nullptr);
        renderTherapyScreenToPpm("02_tbr_confirm_start");
        EXPECT_GT(countNonBlackTherapyPixels(), 500U);
        screen.reset();
    }

    // 3. TBR Active status
    {
        ensureLvglInitialized();
        hmi_ui::TbrScreen screen{};
        screen.create(lv_screen_active(), makeTherapyState(true), 1700000000, {});
        renderTherapyScreenToPpm("03_tbr_active");
        EXPECT_GT(countNonBlackTherapyPixels(), 500U);
        screen.reset();
    }

    // 4. TBR Click-to-Confirm Cancel
    {
        ensureLvglInitialized();
        hmi_ui::TbrScreen screen{};
        screen.create(lv_screen_active(), makeTherapyState(true), 1700000000, {});
        lv_obj_send_event(screen.primaryButton(), LV_EVENT_CLICKED, nullptr);
        renderTherapyScreenToPpm("04_tbr_confirm_cancel");
        EXPECT_GT(countNonBlackTherapyPixels(), 500U);
        screen.reset();
    }

    // 5. Basal Schedule Segment List
    {
        ensureLvglInitialized();
        hmi_ui::BasalEditorScreen screen{};
        screen.create(lv_screen_active(), makeTherapyState(false), makeDefaultTherapyProfile(), 1U, 1U, {});
        renderTherapyScreenToPpm("05_basal_list");
        EXPECT_GT(countNonBlackTherapyPixels(), 500U);
        screen.reset();
    }

    // 6. Basal Edit Segment 0 (00:00 fixed)
    {
        ensureLvglInitialized();
        hmi_ui::BasalEditorScreen screen{};
        screen.create(lv_screen_active(), makeTherapyState(false), makeDefaultTherapyProfile(), 1U, 1U, {});
        screen.openEditSegment(0U);
        renderTherapyScreenToPpm("06_basal_edit_seg0");
        EXPECT_GT(countNonBlackTherapyPixels(), 500U);
        screen.reset();
    }

    // 7. Basal Edit Segment 1 (hour roller + Delete)
    {
        ensureLvglInitialized();
        hmi_ui::BasalEditorScreen screen{};
        screen.create(lv_screen_active(), makeTherapyState(false), makeDefaultTherapyProfile(), 1U, 1U, {});
        screen.openEditSegment(1U);
        renderTherapyScreenToPpm("07_basal_edit_seg");
        EXPECT_GT(countNonBlackTherapyPixels(), 500U);
        screen.reset();
    }

    // 8. Basal Click-to-Confirm Save (TDB preview)
    {
        ensureLvglInitialized();
        hmi_ui::BasalEditorScreen screen{};
        screen.create(lv_screen_active(), makeTherapyState(false), makeDefaultTherapyProfile(), 1U, 1U, {});
        screen.openConfirmSave();
        renderTherapyScreenToPpm("08_basal_confirm_save");
        EXPECT_GT(countNonBlackTherapyPixels(), 500U);
        screen.reset();
    }

    lv_obj_clean(lv_screen_active());
}
#endif // LV_USE_SNAPSHOT
