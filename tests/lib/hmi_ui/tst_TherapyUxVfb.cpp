#include "VfbEncoderHarness.h"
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

    std::array<uint16_t, static_cast<size_t>(W *H)> sTherapyFb{};

    void ensureLvglInitialized()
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

    HmiState makeTherapyState(bool activeTbr = false)
    {
        HmiState st{};
        st.hasPumpState = true;
        st.pump.safetyLimits.maxBasalRateUph = 5.0f;
        st.pump.scheduledBasalRateUph = 0.85f;
        st.pump.effectiveBasalRateUph = activeTbr ? 1.50f : 0.85f;
        st.pump.basalProfile.segmentCount = 3U;
        st.pump.basalProfile.segments[0] = BasalSegment{0U, 0.65f};
        st.pump.basalProfile.segments[1] = BasalSegment{360U, 0.90f};
        st.pump.basalProfile.segments[2] = BasalSegment{1080U, 0.75f};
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
    struct Ctx
    {
        BasalProfile *profile;
        int *count;
    } ctx{&savedProfile, &saveCount};

    hmi_ui::BasalEditorCallbacks cbs{};
    cbs.userData = &ctx;
    cbs.onSave = [](void *ud, const BasalProfile &p) {
        auto *c = static_cast<Ctx *>(ud);
        *(c->profile) = p;
        ++(*(c->count));
    };

    hmi_ui::BasalEditorScreen screen{};
    screen.create(lv_screen_active(), makeTherapyState(false), cbs);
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
    EXPECT_EQ(savedProfile.segmentCount, 3U);
    EXPECT_NEAR(savedProfile.segments[0].rateUph, 1.65f, 0.001f);

    screen.reset();
    encoder.cleanup();
    lv_obj_clean(lv_screen_active());
}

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
        screen.create(lv_screen_active(), makeTherapyState(false), {});
        renderTherapyScreenToPpm("05_basal_list");
        EXPECT_GT(countNonBlackTherapyPixels(), 500U);
        screen.reset();
    }

    // 6. Basal Edit Segment 0 (00:00 fixed)
    {
        ensureLvglInitialized();
        hmi_ui::BasalEditorScreen screen{};
        screen.create(lv_screen_active(), makeTherapyState(false), {});
        screen.openEditSegment(0U);
        renderTherapyScreenToPpm("06_basal_edit_seg0");
        EXPECT_GT(countNonBlackTherapyPixels(), 500U);
        screen.reset();
    }

    // 7. Basal Edit Segment 1 (hour roller + Delete)
    {
        ensureLvglInitialized();
        hmi_ui::BasalEditorScreen screen{};
        screen.create(lv_screen_active(), makeTherapyState(false), {});
        screen.openEditSegment(1U);
        renderTherapyScreenToPpm("07_basal_edit_seg");
        EXPECT_GT(countNonBlackTherapyPixels(), 500U);
        screen.reset();
    }

    // 8. Basal Click-to-Confirm Save (TDB preview)
    {
        ensureLvglInitialized();
        hmi_ui::BasalEditorScreen screen{};
        screen.create(lv_screen_active(), makeTherapyState(false), {});
        screen.openConfirmSave();
        renderTherapyScreenToPpm("08_basal_confirm_save");
        EXPECT_GT(countNonBlackTherapyPixels(), 500U);
        screen.reset();
    }

    lv_obj_clean(lv_screen_active());
}
