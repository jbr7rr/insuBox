#include <AlarmOverlay.h>
#include <KeylockOverlay.h>
#include <KeylockState.h>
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

    lv_indev_data_t makeKeySample(uint32_t key, lv_indev_state_t state)
    {
        lv_indev_data_t data{};
        data.key = key;
        data.state = state;
        data.enc_diff = 0;
        return data;
    }

    bool pressAndRelease(hmi_ui::KeylockState &lock, uint32_t key, bool &justUnlocked, bool &stepChanged)
    {
        lv_indev_data_t press = makeKeySample(key, LV_INDEV_STATE_PRESSED);
        const bool consumed = lock.filter(press, justUnlocked, stepChanged);
        EXPECT_TRUE(consumed);
        EXPECT_EQ(press.state, LV_INDEV_STATE_RELEASED);
        EXPECT_EQ(press.key, 0U);
        EXPECT_EQ(press.enc_diff, 0);

        if (lock.isLocked())
        {
            lv_indev_data_t rel = makeKeySample(key, LV_INDEV_STATE_RELEASED);
            bool relUnlocked = false;
            bool relStepChanged = false;
            EXPECT_TRUE(lock.filter(rel, relUnlocked, relStepChanged));
            EXPECT_FALSE(relUnlocked);
            EXPECT_FALSE(relStepChanged);
        }
        return consumed;
    }

#if LV_USE_SNAPSHOT
    std::array<uint16_t, static_cast<size_t>(W *H)> sKeylockFb{};

    void renderKeylockScreenToPpm(const char *name)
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
                sKeylockFb[static_cast<size_t>(y * W + x)] = pixels[x];
            }
            rowPtr += snap->header.stride;
        }
        lv_draw_buf_destroy(snap);

        const char *outDir = std::getenv("HMI_VFB_KEYLOCK_OUT_DIR");
        if (outDir == nullptr || outDir[0] == '\0')
        {
            outDir = "/tmp/insubox_hmi_vfb_keylock";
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
        for (uint16_t rgb565 : sKeylockFb)
        {
            const uint8_t r = static_cast<uint8_t>(((rgb565 >> 11) & 0x1FU) * 255U / 31U);
            const uint8_t g = static_cast<uint8_t>(((rgb565 >> 5) & 0x3FU) * 255U / 63U);
            const uint8_t b = static_cast<uint8_t>((rgb565 & 0x1FU) * 255U / 31U);
            const uint8_t rgb[3] = {r, g, b};
            std::fwrite(rgb, 1, 3, f);
        }
        std::fclose(f);
    }

    size_t countOverlayPixels()
    {
        size_t count = 0U;
        for (int32_t y = 4; y < H - 4; ++y)
        {
            for (int32_t x = hmi_ui::ACTION_COL_X - 4; x < W - 4; ++x)
            {
                if (sKeylockFb[static_cast<size_t>(y * W + x)] != 0U)
                {
                    ++count;
                }
            }
        }
        return count;
    }

    void vfbNoopFlushCb(lv_display_t *disp, const lv_area_t *, uint8_t *)
    {
        lv_display_flush_ready(disp);
    }

    void resetKeylockScreen()
    {
        if (lv_display_get_default() == nullptr)
        {
            lv_init();
            static std::array<uint16_t, static_cast<size_t>(W * H)> drawBuf{};
            lv_display_t *disp = lv_display_create(W, H);
            lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
            lv_display_set_buffers(disp, drawBuf.data(), nullptr, sizeof(drawBuf), LV_DISPLAY_RENDER_MODE_PARTIAL);
            lv_display_set_flush_cb(disp, vfbNoopFlushCb);
            lv_group_set_default(lv_group_create());
        }
        lv_obj_clean(lv_screen_active());
    }
#endif // LV_USE_SNAPSHOT
} // namespace

TEST(KeylockStateTest, initialState_Should_BeUnlockedAndPassInputThrough)
{
    // Arrange
    hmi_ui::KeylockState lock{};
    lv_indev_data_t sample = makeKeySample(LV_KEY_ENTER, LV_INDEV_STATE_PRESSED);
    bool justUnlocked = false;
    bool stepChanged = false;

    // Act
    const bool consumed = lock.filter(sample, justUnlocked, stepChanged);

    // Assert
    EXPECT_FALSE(lock.isLocked());
    EXPECT_EQ(lock.step(), 0U);
    EXPECT_FALSE(consumed);
    EXPECT_FALSE(justUnlocked);
    EXPECT_FALSE(stepChanged);
    EXPECT_EQ(sample.state, LV_INDEV_STATE_PRESSED);
    EXPECT_EQ(sample.key, static_cast<uint32_t>(LV_KEY_ENTER));
    EXPECT_EQ(hmi_ui::KeylockState::LOCKED_WAKE_TIMEOUT_MS, 8000U);
}

TEST(KeylockStateTest, filter_Should_UnlockOnUpDownEnterSequence)
{
    // Arrange
    hmi_ui::KeylockState lock{};
    lock.lock();
    bool justUnlocked = false;
    bool stepChanged = false;

    // Act & Assert: step 1 (Up = LV_KEY_LEFT)
    pressAndRelease(lock, LV_KEY_LEFT, justUnlocked, stepChanged);
    EXPECT_TRUE(lock.isLocked());
    EXPECT_EQ(lock.step(), 1U);
    EXPECT_FALSE(justUnlocked);
    EXPECT_TRUE(stepChanged);

    // Act & Assert: step 2 (Down = LV_KEY_RIGHT)
    pressAndRelease(lock, LV_KEY_RIGHT, justUnlocked, stepChanged);
    EXPECT_TRUE(lock.isLocked());
    EXPECT_EQ(lock.step(), 2U);
    EXPECT_FALSE(justUnlocked);
    EXPECT_TRUE(stepChanged);

    // Act & Assert: step 3 (Enter = LV_KEY_ENTER)
    pressAndRelease(lock, LV_KEY_ENTER, justUnlocked, stepChanged);
    EXPECT_FALSE(lock.isLocked());
    EXPECT_EQ(lock.step(), 0U);
    EXPECT_TRUE(justUnlocked);
    EXPECT_TRUE(stepChanged);
}

TEST(KeylockStateTest, filter_Should_ResetStepOnWrongKeyAndIgnoreHeldRepeats)
{
    // Arrange
    hmi_ui::KeylockState lock{};
    lock.lock();
    bool justUnlocked = false;
    bool stepChanged = false;

    // Act: hold Up across multiple polls — must advance only once
    lv_indev_data_t hold1 = makeKeySample(LV_KEY_LEFT, LV_INDEV_STATE_PRESSED);
    EXPECT_TRUE(lock.filter(hold1, justUnlocked, stepChanged));
    EXPECT_EQ(lock.step(), 1U);
    EXPECT_TRUE(stepChanged);

    lv_indev_data_t hold2 = makeKeySample(LV_KEY_LEFT, LV_INDEV_STATE_PRESSED);
    EXPECT_TRUE(lock.filter(hold2, justUnlocked, stepChanged));
    EXPECT_EQ(lock.step(), 1U);
    EXPECT_FALSE(stepChanged);

    lv_indev_data_t rel = makeKeySample(LV_KEY_LEFT, LV_INDEV_STATE_RELEASED);
    EXPECT_TRUE(lock.filter(rel, justUnlocked, stepChanged));

    // Act: wrong key (Enter instead of Down) resets progress to 0
    pressAndRelease(lock, LV_KEY_ENTER, justUnlocked, stepChanged);

    // Assert
    EXPECT_TRUE(lock.isLocked());
    EXPECT_EQ(lock.step(), 0U);
    EXPECT_FALSE(justUnlocked);
    EXPECT_TRUE(stepChanged);

    // Act: wrong key from step 0 does not report step change
    pressAndRelease(lock, LV_KEY_RIGHT, justUnlocked, stepChanged);
    EXPECT_TRUE(lock.isLocked());
    EXPECT_EQ(lock.step(), 0U);
    EXPECT_FALSE(stepChanged);

    // Act: Up -> Down -> Up resets from step 2 back to 0
    pressAndRelease(lock, LV_KEY_LEFT, justUnlocked, stepChanged);
    pressAndRelease(lock, LV_KEY_RIGHT, justUnlocked, stepChanged);
    ASSERT_EQ(lock.step(), 2U);
    pressAndRelease(lock, LV_KEY_LEFT, justUnlocked, stepChanged);
    EXPECT_TRUE(lock.isLocked());
    EXPECT_EQ(lock.step(), 0U);
    EXPECT_TRUE(stepChanged);
}

#if LV_USE_SNAPSHOT
TEST(KeylockOverlayVfbTest, renderKeylockContactSheets)
{
    // Arrange
    HmiState state{};
    state.hasPumpState = true;
    state.hasBatteryState = true;
    state.battery.socPercent = 84U;
    state.battery.batteryValid = true;
    state.pump.primed = true;
    state.pump.deliveryReady = true;
    state.pump.reservoirAttached = true;
    state.pump.reservoirLevelKnown = true;
    state.pump.reservoirLevelUnits = 185.0f;
    state.pump.scheduledBasalRateUph = 0.85f;
    state.pump.effectiveBasalRateUph = 0.85f;
    state.pump.timestamp = 1700058720;
    state.pump.timeZone.source = TimeZoneSource::OTHER;

    // 1. MainScreen with KeylockOverlay at step 0
    {
        resetKeylockScreen();
        hmi_ui::MainScreen main{};
        hmi_ui::KeylockOverlay lockOverlay{};
        main.create(lv_screen_active(), {});
        main.update(state);
        lockOverlay.show(lv_screen_active(), 0U);
        EXPECT_TRUE(lockOverlay.isOpen());
        renderKeylockScreenToPpm("01_keylock_main_step0");
        EXPECT_GT(countOverlayPixels(), 300U);
        lockOverlay.close();
        EXPECT_FALSE(lockOverlay.isOpen());
        main.reset();
    }

    // 2. MainScreen with KeylockOverlay at step 2 (Up + Down entered, waiting for OK)
    {
        resetKeylockScreen();
        hmi_ui::MainScreen main{};
        hmi_ui::KeylockOverlay lockOverlay{};
        main.create(lv_screen_active(), {});
        main.update(state);
        lockOverlay.show(lv_screen_active(), 0U);
        lockOverlay.setStep(2U);
        renderKeylockScreenToPpm("02_keylock_main_step2");
        EXPECT_GT(countOverlayPixels(), 300U);
        lockOverlay.close();
        main.reset();
    }

    // 3. AlarmOverlay with KeylockOverlay on top
    {
        resetKeylockScreen();
        hmi_ui::AlarmOverlay alarm{};
        hmi_ui::KeylockOverlay lockOverlay{};
        hmi_ui::AlarmOverlayContent content{
            AlarmSeverity::CRITICAL, "Occlusion", "Check tubing & site", "1/2", "Ack", nullptr};
        alarm.show(lv_screen_active(), nullptr, content, {});
        lockOverlay.show(lv_screen_active(), 1U, hmi_ui::KeylockOverlay::Placement::RIGHT_COLUMN);
        renderKeylockScreenToPpm("03_keylock_alarm_step1");
        EXPECT_GT(countOverlayPixels(), 300U);
        lockOverlay.close();
        alarm.close();
    }
}
#endif // LV_USE_SNAPSHOT
