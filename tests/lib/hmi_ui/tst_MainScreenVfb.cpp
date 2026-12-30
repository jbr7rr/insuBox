#include <MainScreen.h>
#include <UiTheme.h>
#include <WakeKeyFilter.h>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <gtest/gtest.h>
#include <lvgl.h>
#include <string>
#include <sys/stat.h>

namespace
{
    constexpr int32_t W = hmi_ui::DISPLAY_WIDTH;
    constexpr int32_t H = hmi_ui::DISPLAY_HEIGHT;

    std::array<uint16_t, static_cast<size_t>(W *H)> sFramebuffer{};
    std::array<uint16_t, static_cast<size_t>(W *H)> sDrawBuf{};
    lv_display_t *sDisplay = nullptr;
    lv_group_t *sGroup = nullptr;

    void vfbFlushCb(lv_display_t *disp, const lv_area_t *area, uint8_t *pxMap)
    {
        const auto *src = reinterpret_cast<const uint16_t *>(pxMap);
        const int32_t width = area->x2 - area->x1 + 1;
        for (int32_t y = area->y1; y <= area->y2; ++y)
        {
            if (y < 0 || y >= H)
            {
                continue;
            }
            for (int32_t x = area->x1; x <= area->x2; ++x)
            {
                if (x >= 0 && x < W)
                {
                    sFramebuffer[static_cast<size_t>(y * W + x)] = src[(y - area->y1) * width + (x - area->x1)];
                }
            }
        }
        lv_display_flush_ready(disp);
    }

    void ensureLvglInitialized()
    {
        if (sDisplay != nullptr)
        {
            return;
        }
        lv_init();
        sDisplay = lv_display_create(W, H);
        lv_display_set_color_format(sDisplay, LV_COLOR_FORMAT_RGB565);
        lv_display_set_buffers(sDisplay, sDrawBuf.data(), nullptr, sizeof(sDrawBuf), LV_DISPLAY_RENDER_MODE_PARTIAL);
        lv_display_set_flush_cb(sDisplay, vfbFlushCb);

        lv_theme_t *theme = lv_theme_default_init(sDisplay, lv_palette_main(LV_PALETTE_PURPLE),
                                                  lv_palette_main(LV_PALETTE_CYAN), true, hmi_ui::fontSm());
        lv_display_set_theme(sDisplay, theme);

        sGroup = lv_group_create();
        lv_group_set_default(sGroup);
    }

    size_t countNonBlackPixels()
    {
        size_t count = 0U;
        for (uint16_t px : sFramebuffer)
        {
            if (px != 0U)
            {
                ++count;
            }
        }
        return count;
    }

    void dumpFramebufferPpm(const char *name)
    {
        const char *outDir = std::getenv("HMI_VFB_OUT_DIR");
        if (outDir == nullptr || outDir[0] == '\0')
        {
            outDir = "/tmp/insubox_hmi_vfb";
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
        for (uint16_t rgb565 : sFramebuffer)
        {
            const uint8_t r = static_cast<uint8_t>(((rgb565 >> 11) & 0x1FU) * 255U / 31U);
            const uint8_t g = static_cast<uint8_t>(((rgb565 >> 5) & 0x3FU) * 255U / 63U);
            const uint8_t b = static_cast<uint8_t>((rgb565 & 0x1FU) * 255U / 31U);
            const uint8_t rgb[3] = {r, g, b};
            std::fwrite(rgb, 1, 3, f);
        }
        std::fclose(f);
    }

    HmiState makeBaseState()
    {
        HmiState st{};
        st.pump.timeZone.source = TimeZoneSource::OTHER; // UTC
        st.hasPumpState = true;
        st.pump.activeMode = PumpActiveMode::IDLE;
        st.pump.reservoirAttached = true;
        st.pump.reservoirLevelKnown = true;
        st.pump.reservoirLevelUnits = 185.0f;
        st.pump.primed = true;
        st.pump.deliveryReady = true;
        st.pump.scheduledBasalRateUph = 0.85f;
        st.pump.effectiveBasalRateUph = 0.85f;
        st.pump.timestamp = 1700058720; // 14:32 UTC

        st.hasBatteryState = true;
        st.battery.voltageMv = 3920U;
        st.battery.socPercent = 84U;
        st.battery.level = BatteryLevel::NORMAL;
        st.battery.chargeState = ChargeState::DISCHARGING;
        st.battery.batteryValid = true;

        st.hasLastBolus = true;
        st.lastBolusUnits = 3.50f;
        st.lastBolusTimestamp = 1700050500; // 12:15 UTC
        st.btConnected = true;
        st.aid.iobUnits = 1.77f;
        return st;
    }

    void renderState(hmi_ui::MainScreen &screen, const HmiState &state, const char *dumpName, bool focusMenu = false)
    {
        screen.reset();
        lv_obj_clean(lv_screen_active());
        sFramebuffer.fill(0U);
        hmi_ui::MainScreenCallbacks cbs{};
        screen.create(lv_screen_active(), cbs);
        screen.update(state);
        if (focusMenu)
        {
            lv_group_focus_next(sGroup);
        }
        lv_obj_invalidate(lv_screen_active());
        lv_refr_now(sDisplay);
        dumpFramebufferPpm(dumpName);
        EXPECT_GT(countNonBlackPixels(), 500U) << dumpName;

        auto *root = lv_obj_get_child(lv_screen_active(), 0);
        for (uint32_t i = 0U; i < lv_obj_get_child_count(root); ++i)
        {
            auto *obj = lv_obj_get_child(root, i);
            if (lv_obj_is_hidden(obj))
            {
                continue;
            }
            lv_area_t box;
            lv_obj_get_coords(obj, &box);
            EXPECT_GE(box.x1, 0) << dumpName << " widget " << i;
            EXPECT_GE(box.y1, 0) << dumpName << " widget " << i;
            EXPECT_LT(box.x2, W) << dumpName << " widget " << i;
            EXPECT_LT(box.y2, H) << dumpName << " widget " << i;
            if (lv_obj_get_width(obj) == 0)
            {
                continue;
            }
            for (uint32_t j = 0U; j < i; ++j)
            {
                auto *other = lv_obj_get_child(root, j);
                if (lv_obj_is_hidden(other) || lv_obj_get_width(other) == 0)
                {
                    continue;
                }
                lv_area_t prev;
                lv_obj_get_coords(other, &prev);
                // Font line boxes may share leading, but never overlap on the same row.
                if (box.y2 >= prev.y1 && prev.y2 >= box.y1 && std::abs(box.y1 - prev.y1) < 5)
                {
                    EXPECT_TRUE(box.x2 < prev.x1 || prev.x2 < box.x1) << dumpName << " widgets " << i << " and " << j;
                }
            }
        }
    }
} // namespace

class MainScreenVfbTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ensureLvglInitialized();
    }

    hmi_ui::MainScreen mScreen;
};

TEST_F(MainScreenVfbTest, renderMainScreenStates_Should_DrawNonEmptyNonOverlappingFrames)
{
    // Arrange
    const HmiState idle = makeBaseState();

    HmiState tbr = makeBaseState();
    tbr.pump.activeTbr.active = true;
    tbr.pump.activeTbr.rateUph = 1.50f;
    tbr.pump.activeTbr.startTimestamp = tbr.pump.timestamp - 1080;
    tbr.pump.activeTbr.endTimestamp = tbr.pump.timestamp + 42 * 60;
    tbr.pump.effectiveBasalRateUph = 1.50f;

    HmiState bolus = makeBaseState();
    bolus.pump.activeMode = PumpActiveMode::DELIVERING_BOLUS;
    bolus.hasBolusProgress = true;
    bolus.bolusProgress = {3.00f, bolus.pump.timestamp - 20, 1.45f, bolus.pump.timestamp, false};

    HmiState usbLock = makeBaseState();
    usbLock.pump.usbConnected = true;
    usbLock.pump.deliveryReady = false;
    usbLock.battery.usbConnected = true;
    usbLock.battery.chargeState = ChargeState::CHARGING;
    usbLock.battery.socPercent = 100U;

    const std::array<uint16_t, 24> sampleBg = {
        56, 54, 55, 59, 65, 68, 72, 81, 89, 92, 91, 86, 80, 74, 73, 71, 68, 66, 61, 60, 61, 63, 64, 64,
    };

    HmiState cgmOpen = makeBaseState();
    cgmOpen.aid.mode = AidMode::OPEN_LOOP;
    cgmOpen.aid.sensorPaired = true;
    cgmOpen.aid.cgmValid = true;
    cgmOpen.aid.bgMmolL = 6.4f;
    cgmOpen.aid.trend = BgTrend::FLAT;
    cgmOpen.aid.bgAgeMinutes = 2U;
    cgmOpen.aid.bgHistoryCount = static_cast<uint8_t>(sampleBg.size());
    cgmOpen.aid.bgHistoryDeciMmol = sampleBg;

    HmiState aid = cgmOpen;
    aid.aid.mode = AidMode::AUTO;
    aid.aid.iobUnits = 1.8f;
    aid.pump.effectiveBasalRateUph = 1.20f;

    auto rising = aid;
    rising.aid.bgMmolL = 8.7f;
    rising.aid.trend = BgTrend::SLIGHT_UP;
    rising.aid.bgHistoryDeciMmol = {71, 74, 77, 78, 76, 73, 71, 68, 64, 59, 56, 55,
                                    55, 57, 59, 62, 64, 66, 68, 70, 73, 77, 82, 87};

    auto smb = aid;
    smb.pump.activeMode = PumpActiveMode::DELIVERING_BOLUS;
    smb.hasBolusProgress = true;
    smb.bolusProgress = {0.30f, smb.pump.timestamp - 3, 0.10f, smb.pump.timestamp, false};

    auto pairedTbr = tbr;
    pairedTbr.aid = cgmOpen.aid;
    pairedTbr.pump.activeTbr.endTimestamp = pairedTbr.pump.timestamp + 90 * 60;
    pairedTbr.aid.bgMmolL = 14.8f;
    pairedTbr.aid.bgHistoryDeciMmol = {80,  83,  91,  98,  102, 105, 109, 112, 119, 124, 125, 124,
                                       126, 133, 139, 143, 147, 149, 150, 149, 148, 147, 148, 148};

    auto pairedBolus = bolus;
    pairedBolus.aid = cgmOpen.aid;

    auto pairedUsb = usbLock;
    pairedUsb.aid = pairedTbr.aid;
    pairedUsb.aid.iobUnits = 18.88f;

    auto suspended = aid;
    suspended.aid.mode = AidMode::SUSPENDED;
    suspended.pump.effectiveBasalRateUph = 0.0f;
    suspended.aid.bgMmolL = 3.4f;
    suspended.aid.trend = BgTrend::SLIGHT_DOWN;
    suspended.aid.bgHistoryDeciMmol = {71, 75, 76, 75, 71, 65, 62, 61, 62, 64, 60, 57,
                                       55, 53, 52, 49, 47, 45, 43, 41, 38, 37, 36, 34};
    suspended.aid.iobUnits = 0.0f;

    auto unprimedNoCgm = suspended;
    unprimedNoCgm.aid.iobUnits.reset();
    unprimedNoCgm.aid.cgmValid = false;
    unprimedNoCgm.aid.mode = AidMode::OPEN_LOOP;
    unprimedNoCgm.pump.primed = false;
    unprimedNoCgm.pump.deliveryReady = false;

    // Act & Assert
    renderState(mScreen, rising, "01_Rising");
    renderState(mScreen, cgmOpen, "02_Open_loop");
    renderState(mScreen, aid, "03_Auto", true);
    renderState(mScreen, smb, "04_Auto_SMB");
    renderState(mScreen, pairedTbr, "05_TBR");
    renderState(mScreen, pairedBolus, "06_Bolus");
    renderState(mScreen, pairedUsb, "07_USB_lock");
    renderState(mScreen, suspended, "08_Suspended");
    renderState(mScreen, unprimedNoCgm, "09_Unprimed_no_reading");
    renderState(mScreen, idle, "10_idle_basal");
    renderState(mScreen, tbr, "11_tbr_active");
    renderState(mScreen, bolus, "12_bolus_active");
    renderState(mScreen, usbLock, "13_usb_lockout");
}

TEST_F(MainScreenVfbTest, renderFaultAndUnprimedStates_Should_Succeed)
{
    // Arrange
    HmiState unprimed = makeBaseState();
    unprimed.pump.primed = false;
    unprimed.pump.deliveryReady = false;

    HmiState fault = makeBaseState();
    fault.pump.faultLockout = true;
    fault.pump.deliveryReady = false;
    fault.pump.activeMode = PumpActiveMode::FAULT_LOCKOUT;

    HmiState clockJump = makeBaseState();
    clockJump.pump.clockJumpLatched = true;
    clockJump.pump.deliveryReady = false;

    // Act & Assert
    renderState(mScreen, unprimed, "14_unprimed");
    renderState(mScreen, fault, "15_storage_fault");
    renderState(mScreen, clockJump, "16_clock_jump");
}

TEST_F(MainScreenVfbTest, rate_Should_CenterIndependentlyOfCountdown)
{
    // Arrange
    lv_obj_clean(lv_screen_active());
    mScreen.create(lv_screen_active(), {});
    auto state = makeBaseState();
    auto *root = lv_obj_get_child(lv_screen_active(), 0);
    for (int minutes : {42, 90, 0})
    {
        // Act
        state.pump.activeTbr.active = (minutes > 0);
        state.pump.activeTbr.endTimestamp = state.pump.timestamp + minutes * 60;
        state.pump.effectiveBasalRateUph = minutes ? 1.50f : 0.85f;
        mScreen.update(state);
        lv_obj_update_layout(root);

        // Assert
        lv_area_t rate{};
        lv_area_t remaining{};
        const auto count = lv_obj_get_child_count(root);
        for (uint32_t i = 0U; i < count; ++i)
        {
            auto *child = lv_obj_get_child(root, i);
            if (lv_obj_is_hidden(child) || !lv_obj_check_type(child, &lv_label_class))
            {
                continue;
            }
            const char *text = lv_label_get_text(child);
            EXPECT_STRNE(text, "Basal");
            if (std::strcmp(text, minutes ? "1.50 U/h" : "0.85 U/h") == 0)
            {
                lv_obj_get_coords(child, &rate);
            }
            if (std::strcmp(text, (minutes == 42) ? "42m" : "1h30m") == 0)
            {
                lv_obj_get_coords(child, &remaining);
            }
        }
        EXPECT_LE(std::abs(rate.x1 + rate.x2 - (W - 1)), 1);
        if (minutes > 0)
        {
            EXPECT_GT(remaining.x1, rate.x2);
            EXPECT_LT(remaining.x2, W);
        }
    }
}

TEST_F(MainScreenVfbTest, rate_Should_HighlightOnlyTemporaryRate)
{
    // Arrange
    lv_obj_clean(lv_screen_active());
    mScreen.create(lv_screen_active(), {});
    auto state = makeBaseState();
    state.aid.sensorPaired = true;
    state.pump.activeTbr.endTimestamp = state.pump.timestamp + 90 * 60;
    auto *root = lv_obj_get_child(lv_screen_active(), 0);
    for (bool active : {true, false})
    {
        // Act
        state.pump.activeTbr.active = active;
        state.pump.effectiveBasalRateUph = active ? 0.01f : 0.85f;
        mScreen.update(state);
        lv_refr_now(sDisplay);

        // Assert
        bool rateFound = false;
        bool countdownFound = false;
        const auto count = lv_obj_get_child_count(root);
        for (uint32_t i = 0U; i < count; ++i)
        {
            auto *child = lv_obj_get_child(root, i);
            if (lv_obj_is_hidden(child) || !lv_obj_check_type(child, &lv_label_class))
            {
                continue;
            }
            const char *text = lv_label_get_text(child);
            EXPECT_EQ(std::strstr(text, "TBR"), nullptr);
            if (std::strcmp(text, active ? "0.01 U/h" : "0.85 U/h") == 0)
            {
                rateFound = true;
                const auto color = lv_obj_get_style_text_color(child, LV_PART_MAIN);
                EXPECT_EQ(lv_color_to_u16(color),
                          lv_color_to_u16(active ? hmi_ui::colorViolet() : hmi_ui::colorTextPrimary()));
            }
            if (std::strcmp(text, "1h30m") == 0)
            {
                countdownFound = true;
            }
        }
        EXPECT_TRUE(rateFound);
        EXPECT_EQ(countdownFound, active);
    }
}

TEST_F(MainScreenVfbTest, autoLoopIcon_Should_ShowOnlyInAutoMode)
{
    // Arrange
    lv_obj_clean(lv_screen_active());
    mScreen.create(lv_screen_active(), {});
    auto state = makeBaseState();
    state.aid.sensorPaired = true;
    state.aid.iobUnits = 18.88f;
    state.battery.usbConnected = true;
    state.battery.chargeState = ChargeState::CHARGING;
    state.battery.socPercent = 100U;
    for (auto mode : {AidMode::OPEN_LOOP, AidMode::AUTO, AidMode::SUSPENDED, AidMode::AUTO, AidMode::OPEN_LOOP})
    {
        // Act
        state.aid.mode = mode;
        mScreen.update(state);
        lv_refr_now(sDisplay);

        // Assert
        size_t green = 0U;
        for (int y = 0; y < 16; ++y)
        {
            for (int x = 178; x < 194; ++x)
            {
                if (sFramebuffer[static_cast<size_t>(y * W + x)] == lv_color_to_u16(hmi_ui::colorGreen()))
                {
                    ++green;
                }
            }
        }
        EXPECT_EQ(green > 0U, mode == AidMode::AUTO);
        auto *root = lv_obj_get_child(lv_screen_active(), 0);
        const auto count = lv_obj_get_child_count(root);
        for (uint32_t i = 0U; i < count; ++i)
        {
            auto *child = lv_obj_get_child(root, i);
            if (lv_obj_is_hidden(child) || !lv_obj_check_type(child, &lv_label_class))
            {
                continue;
            }
            EXPECT_STRNE(lv_label_get_text(child), "Open");
            EXPECT_STRNE(lv_label_get_text(child), "Auto");
            lv_area_t box;
            lv_obj_get_coords(child, &box);
            if (mode == AidMode::AUTO && box.y1 < 16)
            {
                EXPECT_TRUE(box.x2 < 178 || box.x1 >= 194) << lv_label_get_text(child) << " at " << box.x1;
            }
        }
    }
}

TEST_F(MainScreenVfbTest, largeGlucose_Should_KeepTrendAndAgeInsideReadout)
{
    // Arrange
    lv_obj_clean(lv_screen_active());
    mScreen.create(lv_screen_active(), {});
    auto state = makeBaseState();
    state.aid.sensorPaired = true;
    state.aid.cgmValid = true;
    state.aid.bgMmolL = 28.8f;
    state.aid.trend = BgTrend::DOUBLE_UP;
    auto *root = lv_obj_get_child(lv_screen_active(), 0);

    for (uint16_t minutes : {2U, 18U, 123U})
    {
        // Act
        state.aid.bgAgeMinutes = minutes;
        mScreen.update(state);
        lv_obj_update_layout(root);

        // Assert
        int count = 0;
        for (uint32_t i = 0U; i < lv_obj_get_child_count(root); ++i)
        {
            auto *child = lv_obj_get_child(root, i);
            lv_area_t box;
            lv_obj_get_coords(child, &box);
            if (lv_obj_is_hidden(child) || box.y1 < 16 || box.y1 >= 55 || box.x1 >= 91)
            {
                continue;
            }
            EXPECT_GE(box.x1, 2);
            EXPECT_LT(box.x2, 91);
            ++count;
        }
        EXPECT_EQ(count, 3);
    }
}

TEST_F(MainScreenVfbTest, glucoseDots_Should_UseInclusiveRangeAndClearPreviousColors)
{
    // Arrange
    lv_obj_clean(lv_screen_active());
    mScreen.create(lv_screen_active(), {});
    auto state = makeBaseState();
    state.aid.sensorPaired = true;
    state.aid.cgmValid = true;
    state.aid.bgHistoryCount = 1U;
    const uint16_t red = lv_color_to_u16(hmi_ui::colorRed());
    const uint16_t yellow = lv_color_to_u16(lv_color_hex(0xFFDF00));
    const uint16_t white = lv_color_to_u16(hmi_ui::colorTextPrimary());

    for (uint16_t value : {38U, 39U, 101U, 100U})
    {
        // Act
        state.aid.bgHistoryDeciMmol[0] = value;
        state.aid.bgMmolL = static_cast<float>(value) / 10.0f;
        mScreen.update(state);
        lv_refr_now(sDisplay);

        // Assert
        const uint16_t expected = (value < 39U) ? red : ((value > 100U) ? yellow : white);
        bool found = false;
        for (int y = 19; y < 56; ++y)
        {
            for (int x = 91; x < 281; ++x)
            {
                const uint16_t pixel = sFramebuffer[static_cast<size_t>(y * W + x)];
                if (pixel == red || pixel == yellow || pixel == white)
                {
                    EXPECT_EQ(pixel, expected);
                    found = true;
                }
            }
        }
        EXPECT_TRUE(found) << value;
    }
}

TEST_F(MainScreenVfbTest, iob_Should_DistinguishZeroFromUnavailableAcrossModes)
{
    // Arrange
    lv_obj_clean(lv_screen_active());
    mScreen.create(lv_screen_active(), {});
    auto state = makeBaseState();
    auto *root = lv_obj_get_child(lv_screen_active(), 0);
    auto visibleIob = [root]() -> const char * {
        const auto children = lv_obj_get_child_count(root);
        for (uint32_t i = 0U; i < children; ++i)
        {
            auto *child = lv_obj_get_child(root, i);
            if (!lv_obj_is_hidden(child) && lv_obj_check_type(child, &lv_label_class) && lv_obj_get_x(child) == 125 &&
                lv_obj_get_y(child) == 0)
            {
                return lv_label_get_text(child);
            }
        }
        return nullptr;
    };

    // Act & Assert
    mScreen.update(state);
    lv_obj_update_layout(root);
    EXPECT_STREQ(visibleIob(), "1.77U");

    state.aid.mode = AidMode::AUTO;
    state.aid.iobUnits = 0.0f;
    mScreen.update(state);
    EXPECT_STREQ(visibleIob(), "0.00U");

    state.aid.iobUnits.reset();
    mScreen.update(state);
    EXPECT_STREQ(visibleIob(), "--");
}

TEST_F(MainScreenVfbTest, activeBolus_Should_FocusStopAndHandleOneClick)
{
    // Arrange
    lv_obj_clean(lv_screen_active());
    int stops = 0;
    hmi_ui::MainScreenCallbacks callbacks{};
    callbacks.userData = &stops;
    callbacks.onStop = [](void *data) { ++*static_cast<int *>(data); };
    mScreen.create(lv_screen_active(), callbacks);
    auto state = makeBaseState();
    mScreen.update(state);
    lv_group_focus_next(sGroup);
    auto *menu = lv_group_get_focused(sGroup);

    // Act
    state.pump.activeMode = PumpActiveMode::DELIVERING_BOLUS;
    mScreen.update(state);
    auto *stop = lv_group_get_focused(sGroup);
    ASSERT_NE(stop, nullptr);
    EXPECT_EQ(lv_obj_send_event(stop, LV_EVENT_CLICKED, nullptr), LV_RESULT_OK);

    // Assert
    EXPECT_NE(stop, menu);
    EXPECT_EQ(stops, 1);
}

TEST_F(MainScreenVfbTest, lockout_Should_LeaveOnlyMenuAndAllowStopDuringSmb)
{
    // Arrange
    lv_obj_clean(lv_screen_active());
    struct Actions
    {
        int stops{0};
        int boluses{0};
    } actions;
    hmi_ui::MainScreenCallbacks callbacks{};
    callbacks.userData = &actions;
    callbacks.onBolus = [](void *data) { ++static_cast<Actions *>(data)->boluses; };
    callbacks.onStop = [](void *data) { ++static_cast<Actions *>(data)->stops; };
    mScreen.create(lv_screen_active(), callbacks);
    auto state = makeBaseState();
    state.aid.mode = AidMode::AUTO;
    mScreen.update(state);
    auto *primary = lv_group_get_focused(sGroup);
    ASSERT_NE(primary, nullptr);

    // Act: lock, navigate in both directions and simulate a delayed click.
    state.pump.usbConnected = true;
    state.pump.deliveryReady = false;
    mScreen.update(state);
    auto *menu = lv_group_get_focused(sGroup);
    ASSERT_NE(menu, nullptr);
    EXPECT_NE(primary, menu);
    EXPECT_TRUE(lv_obj_is_hidden(primary));
    lv_group_focus_next(sGroup);
    EXPECT_EQ(lv_group_get_focused(sGroup), menu);
    lv_group_focus_prev(sGroup);
    EXPECT_EQ(lv_group_get_focused(sGroup), menu);
    EXPECT_EQ(lv_obj_send_event(primary, LV_EVENT_CLICKED, nullptr), LV_RESULT_OK);
    EXPECT_EQ(actions.boluses, 0);

    // Assert: on unlock, an SMB can be stopped even before its first progress event.
    state.pump.usbConnected = false;
    state.pump.deliveryReady = true;
    mScreen.update(state);
    EXPECT_FALSE(lv_obj_is_hidden(primary));
    state.pump.activeMode = PumpActiveMode::DELIVERING_BOLUS;
    mScreen.update(state);
    EXPECT_EQ(lv_group_get_focused(sGroup), primary);
    EXPECT_STREQ(lv_label_get_text(lv_obj_get_child(primary, 0)), "Stop");
    EXPECT_EQ(lv_obj_send_event(primary, LV_EVENT_CLICKED, nullptr), LV_RESULT_OK);
    EXPECT_EQ(actions.stops, 1);
    EXPECT_EQ(actions.boluses, 0);
}

TEST_F(MainScreenVfbTest, wakeKeyFilter_Should_ConsumeAllThreeKeysAndRepeatsWithoutMovingFocusOffStop)
{
    // Arrange — real LVGL encoder input device with Stop focused during priming
    struct SimInput
    {
        hmi_ui::WakeKeyFilter filter{};
        bool displayOn{false};
        lv_indev_state_t state{LV_INDEV_STATE_RELEASED};
        uint32_t key{0U};
        int16_t encDiff{0};
    } sim{};

    lv_indev_t *indev = lv_indev_create();
    ASSERT_NE(indev, nullptr);
    lv_indev_set_type(indev, LV_INDEV_TYPE_ENCODER);
    lv_indev_set_group(indev, sGroup);
    lv_indev_set_user_data(indev, &sim);
    lv_indev_set_read_cb(indev, [](lv_indev_t *dev, lv_indev_data_t *data) {
        auto *s = static_cast<SimInput *>(lv_indev_get_user_data(dev));
        data->state = s->state;
        data->key = s->key;
        data->enc_diff = s->encDiff;
        bool shouldWake = false;
        (void)s->filter.filter(*data, s->displayOn, shouldWake);
        if (shouldWake)
        {
            s->displayOn = true;
        }
    });

    lv_obj_clean(lv_screen_active());
    int stops = 0;
    int menus = 0;
    struct ActionCounts
    {
        int *stops;
        int *menus;
    } counts{&stops, &menus};
    hmi_ui::MainScreenCallbacks callbacks{};
    callbacks.userData = &counts;
    callbacks.onStop = [](void *d) { ++(*static_cast<ActionCounts *>(d)->stops); };
    callbacks.onMenu = [](void *d) { ++(*static_cast<ActionCounts *>(d)->menus); };
    mScreen.create(lv_screen_active(), callbacks);

    auto state = makeBaseState();
    state.pump.activeMode = PumpActiveMode::PRIMING;
    mScreen.update(state);
    auto *stopBtn = lv_group_get_focused(sGroup);
    ASSERT_NE(stopBtn, nullptr);
    EXPECT_STREQ(lv_label_get_text(lv_obj_get_child(stopBtn, 0)), "Stop");

    // Act & Assert — wake with LEFT, RIGHT, and ENTER (including held repeats before release)
    for (uint32_t wakeKey :
         {static_cast<uint32_t>(LV_KEY_LEFT), static_cast<uint32_t>(LV_KEY_RIGHT), static_cast<uint32_t>(LV_KEY_ENTER)})
    {
        sim.displayOn = false;
        sim.state = LV_INDEV_STATE_PRESSED;
        sim.key = wakeKey;
        sim.encDiff = (wakeKey == LV_KEY_LEFT) ? -1 : ((wakeKey == LV_KEY_RIGHT) ? 1 : 0);

        // Initial wake press
        lv_indev_read(indev);
        EXPECT_TRUE(sim.displayOn);
        EXPECT_EQ(lv_group_get_focused(sGroup), stopBtn);
        EXPECT_EQ(stops, 0);
        EXPECT_EQ(menus, 0);

        // Held repeat before release must also be swallowed
        lv_indev_read(indev);
        EXPECT_EQ(lv_group_get_focused(sGroup), stopBtn);
        EXPECT_EQ(stops, 0);
        EXPECT_EQ(menus, 0);

        // Release
        sim.state = LV_INDEV_STATE_RELEASED;
        sim.key = 0U;
        sim.encDiff = 0;
        lv_indev_read(indev);
        EXPECT_EQ(lv_group_get_focused(sGroup), stopBtn);
        EXPECT_EQ(stops, 0);
        EXPECT_EQ(menus, 0);
    }

    // After release, a deliberate Enter press clicks Stop
    sim.state = LV_INDEV_STATE_PRESSED;
    sim.key = LV_KEY_ENTER;
    lv_indev_read(indev);
    sim.state = LV_INDEV_STATE_RELEASED;
    lv_indev_read(indev);
    EXPECT_EQ(stops, 1);
    EXPECT_EQ(menus, 0);

    lv_indev_delete(indev);
}

TEST_F(MainScreenVfbTest, time_Should_BeLocal_AndMissing_When_NoTimeZoneIsSet)
{
    // Arrange
    const auto shows = [](const char *text) {
        auto *root = lv_obj_get_child(lv_screen_active(), 0);
        for (uint32_t i = 0U; i < lv_obj_get_child_count(root); ++i)
        {
            auto *obj = lv_obj_get_child(root, i);
            if (!lv_obj_is_hidden(obj) && lv_obj_check_type(obj, &lv_label_class) &&
                std::string(lv_label_get_text(obj)) == text)
            {
                return true;
            }
        }
        return false;
    };
    HmiState state = makeBaseState();
    state.btConnected = false;
    state.aid = {};

    // Act and assert: UTC
    renderState(mScreen, state, "time_utc");
    EXPECT_TRUE(shows("14:32"));

    // Act and assert: New York in winter
    state.pump.timeZone.offsets.standardOffsetMinutes = -300;
    renderState(mScreen, state, "time_local");
    EXPECT_TRUE(shows("09:32"));
    EXPECT_FALSE(state.isBolusBlocked());

    // Act and assert: not set
    state.pump.timeZone = {};
    state.pump.deliveryReady = false;
    renderState(mScreen, state, "time_zone_not_set");
    EXPECT_TRUE(shows("--:--"));
    EXPECT_TRUE(shows("Set time zone"));
    EXPECT_TRUE(state.isBolusBlocked());

    // Act and assert: stopped by the user
    state = makeBaseState();
    state.btConnected = false;
    state.aid = {};
    state.pump.therapyStopped = true;
    state.pump.deliveryReady = false;
    renderState(mScreen, state, "therapy_stopped");
    EXPECT_TRUE(shows("Stopped"));
    EXPECT_TRUE(shows("Menu > Therapy"));
    EXPECT_TRUE(state.isBolusBlocked());
}

TEST_F(MainScreenVfbTest, CalibratingModeRendersProgressBarAndKeepsStopVisibleEvenWhenUncalibrated)
{
    // Arrange
    HmiState state = makeBaseState();
    state.btConnected = false;
    state.aid = {};
    state.pump.calibrated = false;
    state.pump.primed = false;
    state.pump.deliveryReady = false;
    state.pump.activeMode = PumpActiveMode::CALIBRATING;
    state.hasCalibrationProgress = true;
    state.calibrationProgress = CalibrationProgressUpdate{45U, false, CalibrationOutcome::NONE};

    // Act
    renderState(mScreen, state, "calibrating_45");

    // Assert — Stop button stays visible and progress text is shown
    auto *root = lv_obj_get_child(lv_screen_active(), 0);
    bool foundCal = false;
    bool foundStop = false;
    for (uint32_t i = 0U; i < lv_obj_get_child_count(root); ++i)
    {
        auto *obj = lv_obj_get_child(root, i);
        if (!lv_obj_is_hidden(obj) && lv_obj_check_type(obj, &lv_label_class))
        {
            const std::string txt(lv_label_get_text(obj));
            if (txt == "Calibrating 45%")
            {
                foundCal = true;
            }
        }
        if (!lv_obj_is_hidden(obj) && lv_obj_get_child_count(obj) > 0U)
        {
            auto *child = lv_obj_get_child(obj, 0);
            if (child != nullptr && lv_obj_check_type(child, &lv_label_class) &&
                std::string(lv_label_get_text(child)) == "Stop")
            {
                foundStop = true;
            }
        }
    }
    EXPECT_TRUE(foundCal);
    EXPECT_TRUE(foundStop);

    // Act — 100% progress render
    state.calibrationProgress.percent = 100U;
    renderState(mScreen, state, "calibrating_100");
}
