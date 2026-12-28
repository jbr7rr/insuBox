#include "VfbEncoderHarness.h"

#include <AlarmOverlay.h>
#include <PairPhoneScreen.h>
#include <UiTheme.h>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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

    struct Answers
    {
        int back{0};
        int accepted{0};
        int rejected{0};
        int alarmsAcknowledged{0};
    };

    hmi_ui::PairPhoneCallbacks countAnswers(Answers &answers)
    {
        hmi_ui::PairPhoneCallbacks callbacks{};
        callbacks.userData = &answers;
        callbacks.onBack = [](void *userData) { ++static_cast<Answers *>(userData)->back; };
        callbacks.onPasskeyAnswer = [](void *userData, bool accept) {
            auto *counts = static_cast<Answers *>(userData);
            accept ? ++counts->accepted : ++counts->rejected;
        };
        return callbacks;
    }

    void showOcclusion(hmi_ui::AlarmOverlay &overlay, lv_indev_t *input, Answers &answers)
    {
        hmi_ui::AlarmOverlayContent content{};
        content.severity = AlarmSeverity::CRITICAL;
        content.title = "Occlusion";
        content.detail = "Delivery stopped";
        content.buttonText = "Ack";
        hmi_ui::AlarmOverlayCallbacks callbacks{};
        callbacks.userData = &answers;
        callbacks.onDismiss = [](void *userData) { ++static_cast<Answers *>(userData)->alarmsAcknowledged; };
        overlay.show(lv_screen_active(), input, content, callbacks);
    }

    /** The page is one child of the screen, whatever it shows, so an overlay added later covers all of it. */
    bool isOnTop(const hmi_ui::PairPhoneScreen &screen, const hmi_ui::AlarmOverlay &overlay)
    {
        return screen.isCreated() && overlay.isOpen() && lv_obj_get_child_count(lv_screen_active()) == 2U;
    }
}

TEST(PairPhoneVfbTest, page_Should_CountDownAndShowTheResult)
{
    // Arrange
    resetScreen();
    Answers answers{};
    hmi_ui::PairPhoneScreen screen{};
    hmi_test::VfbEncoderHarness input;
    input.init();
    screen.create(lv_screen_active(), countAnswers(answers));

    // Act & Assert
    screen.update(BtPairingState::OPEN, 120U, true);
    EXPECT_STREQ(screen.statusText(), "Waiting for phone");
    EXPECT_STREQ(screen.countdownText(), "2:00");
    saveImage("open");
    input.tick(2100U);
    EXPECT_STREQ(screen.countdownText(), "1:58");

    ASSERT_TRUE(screen.showPasskey(105205U));
    saveImage("passkey");
    screen.hidePasskey();

    screen.update(BtPairingState::FAILED, 90U, true);
    EXPECT_STREQ(screen.statusText(), "Pairing failed");
    EXPECT_STREQ(screen.countdownText(), "1:30");
    saveImage("failed");

    screen.update(BtPairingState::SUCCEEDED, 0U, true);
    EXPECT_STREQ(screen.statusText(), "Phone paired");
    EXPECT_STREQ(screen.countdownText(), "");
    saveImage("paired");
    screen.reset();
}

TEST(PairPhoneVfbTest, backButton_Should_LeaveThePage)
{
    // Arrange
    resetScreen();
    Answers answers{};
    hmi_ui::PairPhoneScreen screen{};
    hmi_test::VfbEncoderHarness input;
    input.init();
    screen.create(lv_screen_active(), countAnswers(answers));

    // Act
    input.clickEnter();

    // Assert
    EXPECT_EQ(answers.back, 1);
    screen.reset();
    EXPECT_FALSE(screen.isCreated());
    EXPECT_STREQ(screen.statusText(), "");
    EXPECT_STREQ(screen.countdownText(), "");
}

TEST(PairPhoneVfbTest, passkey_Should_BeRejected_When_EnterIsPressedWithoutChoosing)
{
    // Arrange
    resetScreen();
    Answers answers{};
    hmi_ui::PairPhoneScreen screen{};
    hmi_test::VfbEncoderHarness input;
    input.init();
    screen.create(lv_screen_active(), countAnswers(answers));
    ASSERT_TRUE(screen.showPasskey(1234U));

    // Act
    input.clickEnter();

    // Assert
    EXPECT_EQ(answers.rejected, 1);
    EXPECT_EQ(answers.accepted, 0);
    EXPECT_EQ(answers.back, 0);
    EXPECT_FALSE(screen.isPasskeyShown());
    input.clickEnter(); // Back on the countdown page.
    EXPECT_EQ(answers.back, 1);
    screen.reset();
}

TEST(PairPhoneVfbTest, passkey_Should_OnlyOfferItsOwnButtons)
{
    // Arrange
    resetScreen();
    Answers answers{};
    hmi_ui::PairPhoneScreen screen{};
    hmi_test::VfbEncoderHarness input;
    input.init();
    screen.create(lv_screen_active(), countAnswers(answers));
    ASSERT_TRUE(screen.showPasskey(1234U));

    // Act: from Reject up to Accept.
    input.pressUp();
    input.clickEnter();
    EXPECT_EQ(answers.accepted, 1);

    // Act: all the way round. The hidden back button must not be reachable.
    ASSERT_TRUE(screen.showPasskey(1234U));
    input.pressDown(2);
    input.clickEnter();

    // Assert
    EXPECT_EQ(answers.rejected, 1);
    EXPECT_EQ(answers.back, 0);
    screen.reset();
}

TEST(PairPhoneVfbTest, alarm_Should_CoverThePasskeyAndOwnTheButtons_When_ItComesSecond)
{
    // Arrange
    resetScreen();
    Answers answers{};
    hmi_ui::PairPhoneScreen screen{};
    hmi_ui::AlarmOverlay overlay{};
    hmi_test::VfbEncoderHarness input;
    input.init();
    screen.create(lv_screen_active(), countAnswers(answers));
    ASSERT_TRUE(screen.showPasskey(1234U));

    // Act
    showOcclusion(overlay, input.indev(), answers);
    ASSERT_TRUE(isOnTop(screen, overlay));
    input.clickEnter();

    // Assert: the alarm got the press, the passkey still waits.
    EXPECT_EQ(answers.alarmsAcknowledged, 1);
    EXPECT_EQ(answers.accepted + answers.rejected, 0);
    EXPECT_TRUE(screen.isPasskeyShown());
    input.pressUp();
    input.clickEnter();
    EXPECT_EQ(answers.accepted, 1);
    screen.reset();
}

TEST(PairPhoneVfbTest, alarm_Should_StayOnTopAndOwnTheButtons_When_ThePasskeyComesSecond)
{
    // Arrange
    resetScreen();
    Answers answers{};
    hmi_ui::PairPhoneScreen screen{};
    hmi_ui::AlarmOverlay overlay{};
    hmi_test::VfbEncoderHarness input;
    input.init();
    screen.create(lv_screen_active(), countAnswers(answers));
    showOcclusion(overlay, input.indev(), answers);
#if LV_USE_SNAPSHOT
    lv_draw_buf_t *before = lv_snapshot_take(lv_screen_active(), LV_COLOR_FORMAT_RGB565);
    ASSERT_NE(before, nullptr);
#endif

    // Act
    ASSERT_TRUE(screen.showPasskey(1234U));

    // Assert: the display still shows exactly the alarm.
    ASSERT_TRUE(isOnTop(screen, overlay));
#if LV_USE_SNAPSHOT
    saveImage("alarm");
    lv_draw_buf_t *after = lv_snapshot_take(lv_screen_active(), LV_COLOR_FORMAT_RGB565);
    ASSERT_NE(after, nullptr);
    EXPECT_EQ(std::memcmp(before->data, after->data, before->data_size), 0);
    lv_draw_buf_destroy(before);
    lv_draw_buf_destroy(after);
#endif
    input.clickEnter();
    EXPECT_EQ(answers.alarmsAcknowledged, 1);
    EXPECT_EQ(answers.accepted + answers.rejected, 0);
    EXPECT_TRUE(screen.isPasskeyShown());
#if !LV_USE_SNAPSHOT && defined(CONFIG_SYS_HEAP_RUNTIME_STATS)
    // Same budget as the other pages: 28 KiB of the app's 32 KiB pool.
    lv_mem_monitor_t peak{};
    lv_mem_monitor(&peak);
    EXPECT_GT(peak.max_used, 0U);
    EXPECT_LE(peak.max_used, 28672U);
#endif
    screen.reset();
}

TEST(PairPhoneVfbTest, page_Should_RefuseIncompleteInput)
{
    resetScreen();
    Answers answers{};
    hmi_ui::PairPhoneScreen screen{};
    screen.create(lv_screen_active(), {});
    screen.update(BtPairingState::OPEN, 10U, false);
    EXPECT_FALSE(screen.isCreated());
    EXPECT_FALSE(screen.showPasskey(1U));

    screen.create(lv_screen_active(), countAnswers(answers));
    EXPECT_FALSE(screen.showPasskey(1000000U));
    EXPECT_FALSE(screen.isPasskeyShown());
    screen.reset();
}
