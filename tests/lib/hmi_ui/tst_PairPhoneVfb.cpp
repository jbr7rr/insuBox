#include "VfbEncoderHarness.h"

#include <PairPhoneScreen.h>
#include <UiTheme.h>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <gtest/gtest.h>

namespace
{
    constexpr int32_t W = hmi_ui::DISPLAY_WIDTH;
    constexpr int32_t H = hmi_ui::DISPLAY_HEIGHT;

    void resetScreen()
    {
        if (lv_display_get_default() == nullptr)
        {
            lv_init();
            static std::array<uint16_t, static_cast<size_t>(W * H)> drawBuf{};
            lv_display_t *disp = lv_display_create(W, H);
            lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
            lv_display_set_buffers(disp, drawBuf.data(), nullptr, sizeof(drawBuf), LV_DISPLAY_RENDER_MODE_PARTIAL);
            // Without this, LVGL waits forever for the first redraw to finish.
            lv_display_set_flush_cb(disp,
                                    [](lv_display_t *d, const lv_area_t *, uint8_t *) { lv_display_flush_ready(d); });
            lv_group_set_default(lv_group_create());
        }
        lv_obj_clean(lv_screen_active());
    }

    /** Write the page as an image when HMI_VFB_PAIR_OUT is set, for visual review. */
    void saveImage([[maybe_unused]] const char *name)
    {
#if LV_USE_SNAPSHOT
        const char *outDir = std::getenv("HMI_VFB_PAIR_OUT");
        lv_draw_buf_t *snap = lv_snapshot_take(lv_screen_active(), LV_COLOR_FORMAT_RGB565);
        ASSERT_NE(snap, nullptr);
        if (outDir != nullptr)
        {
            char path[256];
            snprintf(path, sizeof(path), "%s/%s.rgb565", outDir, name);
            FILE *file = std::fopen(path, "wb");
            ASSERT_NE(file, nullptr);
            for (int32_t y = 0; y < H; ++y)
            {
                std::fwrite(snap->data + (static_cast<size_t>(y) * snap->header.stride), 2U, W, file);
            }
            std::fclose(file);
        }
        lv_draw_buf_destroy(snap);
#endif
    }
}

TEST(PairPhoneVfbTest, page_Should_CountDownAndShowTheResult)
{
    // Arrange
    resetScreen();
    hmi_ui::PairPhoneScreen screen{};
    hmi_ui::PairPhoneCallbacks callbacks{};
    callbacks.onBack = [](void *) {};
    hmi_test::VfbEncoderHarness input;
    input.init();
    screen.create(lv_screen_active(), callbacks);

    // Act & Assert
    screen.update(BtPairingState::OPEN, 120U, true);
    EXPECT_STREQ(screen.statusText(), "Replaces current phone\nOpen for 2:00");
    saveImage("open");
    input.tick(2100U);
    EXPECT_STREQ(screen.statusText(), "Replaces current phone\nOpen for 1:58");

    screen.update(BtPairingState::FAILED, 90U, true);
    EXPECT_STREQ(screen.statusText(), "Pairing failed, try again\nOpen for 1:30");
    saveImage("failed");

    screen.update(BtPairingState::SUCCEEDED, 0U, true);
    EXPECT_STREQ(screen.statusText(), "Phone paired");
    saveImage("paired");
#if !LV_USE_SNAPSHOT && defined(CONFIG_SYS_HEAP_RUNTIME_STATS)
    // Same budget as the other pages: 28 KiB of the app's 32 KiB pool.
    lv_mem_monitor_t peak{};
    lv_mem_monitor(&peak);
    EXPECT_GT(peak.max_used, 0U);
    EXPECT_LE(peak.max_used, 28672U);
#endif
    screen.reset();
}

TEST(PairPhoneVfbTest, backButton_Should_LeaveThePage)
{
    // Arrange
    resetScreen();
    hmi_ui::PairPhoneScreen screen{};
    int backCount = 0;
    hmi_ui::PairPhoneCallbacks callbacks{};
    callbacks.userData = &backCount;
    callbacks.onBack = [](void *userData) { ++(*static_cast<int *>(userData)); };
    hmi_test::VfbEncoderHarness input;
    input.init();
    screen.create(lv_screen_active(), callbacks);

    // Act
    input.setRawKey(LV_KEY_ENTER, LV_INDEV_STATE_PRESSED);
    input.tick(60U);
    input.setRawKey(LV_KEY_ENTER, LV_INDEV_STATE_RELEASED);
    input.tick(60U);

    // Assert
    EXPECT_EQ(backCount, 1);
    screen.reset();
    EXPECT_FALSE(screen.isCreated());
    EXPECT_STREQ(screen.statusText(), "");
}

TEST(PairPhoneVfbTest, create_Should_RefuseMissingBackCallback)
{
    resetScreen();
    hmi_ui::PairPhoneScreen screen{};
    screen.create(lv_screen_active(), {});
    screen.update(BtPairingState::OPEN, 10U, false);
    EXPECT_FALSE(screen.isCreated());
}
