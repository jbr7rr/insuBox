#include "MainScreen.h"

#include "TimeText.h"
#include "UiTheme.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>

namespace hmi_ui
{
    // Chart values are stored in tenths of mmol/L. Both endpoints are in range.
    constexpr int32_t BG_LOW = 39;
    constexpr int32_t BG_HIGH = 100;

    void MainScreen::reset()
    {
        *this = MainScreen{};
    }

    void MainScreen::create(lv_obj_t *parent, const MainScreenCallbacks &callbacks)
    {
        reset();
        if (!parent)
        {
            return;
        }
        mCallbacks = callbacks;
        mRoot = lv_obj_create(parent);
        if (!mRoot)
        {
            return;
        }
        lv_obj_remove_style_all(mRoot);
        lv_obj_set_size(mRoot, DISPLAY_WIDTH, DISPLAY_HEIGHT);
        lv_obj_set_style_bg_color(mRoot, colorBg(), 0);
        lv_obj_set_style_bg_opa(mRoot, LV_OPA_COVER, 0);
        lv_obj_set_scrollable(mRoot, false);
        lv_obj_add_event_cb(mRoot, drawInsulinIcons, LV_EVENT_DRAW_MAIN, this);

        auto label = [this](const lv_font_t *font, lv_color_t color) {
            auto *obj = lv_label_create(mRoot);
            lv_obj_set_style_text_font(obj, font, 0);
            lv_obj_set_style_text_color(obj, color, 0);
            lv_label_set_text(obj, "");
            return obj;
        };
        mTimeLabel = label(fontSm(), colorTextPrimary());
        mIobLabel = label(fontSm(), colorTextPrimary());
        mReservoirLabel = label(fontSm(), colorTextMuted());
        mBatteryLabel = label(fontSm(), colorTextMuted());
        mIconsLabel = label(fontSm(), colorTextMuted());

        mAutoLoop = lv_obj_create(mRoot);
        lv_obj_remove_style_all(mAutoLoop);
        lv_obj_set_size(mAutoLoop, 16, 16);
        lv_obj_set_pos(mAutoLoop, 178, 0);
        lv_obj_add_event_cb(mAutoLoop, drawAutoLoop, LV_EVENT_DRAW_MAIN, nullptr);
        lv_obj_set_hidden(mAutoLoop, true);

        mBadgeLabel = label(fontSm(), colorTextPrimary());
        mHeroLabel = label(fontXl(), colorTextPrimary());
        mSubLabel = label(fontSm(), colorTextMuted());
        mBgLabel = label(fontXl(), colorGreen());
        mAgeLabel = label(fontXs(), colorTextMuted());

        mTrendArrow = lv_obj_create(mRoot);
        lv_obj_remove_style_all(mTrendArrow);
        lv_obj_set_size(mTrendArrow, 24, 20);
        lv_obj_add_event_cb(mTrendArrow, drawTrend, LV_EVENT_DRAW_MAIN, this);

        mProgressBar = lv_bar_create(mRoot);
        lv_obj_set_style_bg_color(mProgressBar, colorDivider(), 0);
        lv_obj_set_style_bg_opa(mProgressBar, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(mProgressBar, colorViolet(), LV_PART_INDICATOR);
        lv_obj_set_hidden(mProgressBar, true);

        createChart();
        createActions();
    }

    void MainScreen::createChart()
    {
        mBgChart = lv_chart_create(mRoot);
        lv_obj_remove_style_all(mBgChart);
        lv_obj_set_size(mBgChart, 190, 38);
        lv_obj_align(mBgChart, LV_ALIGN_RIGHT_MID, -3, -1);
        lv_chart_set_type(mBgChart, LV_CHART_TYPE_LINE);
        lv_chart_set_point_count(mBgChart, AidDisplayState::MAX_BG_HISTORY_POINTS);
        lv_chart_set_axis_range(mBgChart, LV_CHART_AXIS_PRIMARY_Y, 0, 160);
        lv_chart_set_div_line_count(mBgChart, 0, 0);
        lv_obj_add_event_cb(
            mBgChart,
            [](lv_event_t *event) {
                auto *self = static_cast<MainScreen *>(lv_event_get_user_data(event));
                auto *layer = lv_event_get_layer(event);
                if (!self || !layer || self->mPlotMax <= 0)
                {
                    return;
                }
                lv_area_t box;
                lv_obj_get_content_coords(self->mBgChart, &box);
                lv_draw_line_dsc_t guide;
                lv_draw_line_dsc_init(&guide);
                guide.width = 1;
                guide.color = lv_color_hex(0x503E70);
                guide.p1.x = box.x1;
                guide.p2.x = box.x2;
                for (int limit : {BG_LOW, BG_HIGH})
                {
                    guide.p1.y = guide.p2.y = box.y2 - (box.y2 - box.y1) * limit / self->mPlotMax;
                    lv_draw_line(layer, &guide);
                }
            },
            LV_EVENT_DRAW_MAIN_BEGIN, this);
        lv_obj_set_style_pad_all(mBgChart, 2, 0);
        lv_obj_set_style_radius(mBgChart, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
        lv_obj_set_style_bg_opa(mBgChart, LV_OPA_COVER, LV_PART_INDICATOR);
        lv_obj_set_style_line_width(mBgChart, 0, LV_PART_ITEMS);
        mBgSeries = lv_chart_add_series(mBgChart, colorTextPrimary(), LV_CHART_AXIS_PRIMARY_Y);
        mLowSeries = lv_chart_add_series(mBgChart, colorRed(), LV_CHART_AXIS_PRIMARY_Y);
        mHighSeries = lv_chart_add_series(mBgChart, lv_color_hex(0xFFDF00), LV_CHART_AXIS_PRIMARY_Y);
        lv_obj_set_hidden(mBgChart, true);
    }

    void MainScreen::createActions()
    {
        mPrimaryBtn = lv_button_create(mRoot);
        styleActionButton(mPrimaryBtn, false);
        mPrimaryBtnLabel = lv_label_create(mPrimaryBtn);
        lv_label_set_text(mPrimaryBtnLabel, "Bolus");
        lv_obj_center(mPrimaryBtnLabel);

        lv_obj_add_event_cb(
            mPrimaryBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<MainScreen *>(lv_event_get_user_data(e));
                if (self == nullptr || self->mBlocked)
                {
                    return;
                }
                if (self->mPrimaryActionIsStop)
                {
                    if (self->mCallbacks.onStop != nullptr)
                    {
                        self->mCallbacks.onStop(self->mCallbacks.userData);
                    }
                }
                else if (self->mCallbacks.onBolus != nullptr)
                {
                    self->mCallbacks.onBolus(self->mCallbacks.userData);
                }
            },
            LV_EVENT_CLICKED, this);

        mMenuBtn = lv_button_create(mRoot);
        styleActionButton(mMenuBtn, false);
        lv_obj_t *menuLabel = lv_label_create(mMenuBtn);
        lv_label_set_text(menuLabel, "Menu");
        lv_obj_center(menuLabel);

        lv_obj_add_event_cb(
            mMenuBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<MainScreen *>(lv_event_get_user_data(e));
                if (self != nullptr && self->mCallbacks.onMenu != nullptr)
                {
                    self->mCallbacks.onMenu(self->mCallbacks.userData);
                }
            },
            LV_EVENT_CLICKED, this);
    }

    void MainScreen::update(const HmiState &state)
    {
        if (!isCreated())
        {
            return;
        }
        const bool paired = state.aid.sensorPaired || state.aid.mode != AidMode::NONE;
        updateTelemetry(state);
        updatePrimaryZone(state);
        if (!paired)
        {
            // Center the status in the middle band; keep the rate centered regardless of countdown length.
            lv_obj_update_layout(mRoot);
            const int32_t middle = (lv_obj_get_height(mTimeLabel) + 56) / 2;
            const int32_t modeWidth = lv_obj_get_width(mBadgeLabel);
            const int32_t valueWidth = lv_obj_get_width(mHeroLabel);
            const int32_t gap = (valueWidth > 0 && modeWidth > 0) ? 14 : 0;
            const int32_t left = (DISPLAY_WIDTH - modeWidth - gap - valueWidth) / 2;
            const bool centerValue = (valueWidth > 0);
            const int32_t valueX = centerValue ? (DISPLAY_WIDTH - valueWidth) / 2 : left + modeWidth + gap;
            const int32_t modeX =
                centerValue ? std::min(valueX + valueWidth + gap, DISPLAY_WIDTH - modeWidth - 4) : left;
            lv_obj_set_pos(mBadgeLabel, modeX, middle - lv_obj_get_height(mBadgeLabel) / 2);
            lv_obj_set_pos(mHeroLabel, valueX, middle - lv_obj_get_height(mHeroLabel) / 2);
        }
        updateActionButtons(state);
    }

    void MainScreen::updateIob(const AidDisplayState &aid)
    {
        char text[24];
        const auto *font = fontSm();
        constexpr int MAX_IOB_WIDTH = 51;
        bool available = aid.iobUnits && std::isfinite(*aid.iobUnits);
        if (available)
        {
            const int len = snprintf(text, sizeof(text), "%.2fU", static_cast<double>(*aid.iobUnits));
            lv_point_t size{};
            lv_text_get_size(&size, text, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
            if (size.x > MAX_IOB_WIDTH)
            {
                font = fontXs();
                lv_text_get_size(&size, text, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
            }
            available = (len > 0 && len < static_cast<int>(sizeof(text)) && size.x <= MAX_IOB_WIDTH);
        }
        lv_label_set_text(mIobLabel, available ? text : "--");
        lv_obj_set_style_text_color(mIobLabel, available ? colorTextPrimary() : colorTextMuted(), 0);
        lv_obj_set_style_text_font(mIobLabel, font, 0);
        lv_obj_set_pos(mIobLabel, 125, 0);
    }

    void MainScreen::updateTelemetry(const HmiState &state)
    {
        updateIob(state.aid);
        for (auto *obj : {mTimeLabel, mReservoirLabel, mIconsLabel, mBatteryLabel})
        {
            lv_obj_set_style_text_font(obj, fontSm(), 0);
        }
        lv_obj_set_pos(mTimeLabel, 4, 0);
        lv_obj_set_pos(mReservoirLabel, 63, 0);
        lv_obj_align(mIconsLabel, LV_ALIGN_TOP_RIGHT, -62, 0);
        lv_obj_align(mBatteryLabel, LV_ALIGN_TOP_RIGHT, -5, 0);

        const bool automatic = (state.aid.mode == AidMode::AUTO);
        lv_obj_set_hidden(mAutoLoop, !automatic);
        if (automatic && state.btConnected && (state.pump.usbConnected || state.battery.usbConnected))
        {
            lv_obj_set_style_text_font(mIconsLabel, fontXs(), 0);
            lv_obj_align(mIconsLabel, LV_ALIGN_TOP_RIGHT, -57, 1);
        }

        char timeBuf[16];
        if (state.pump.clockJumpLatched)
        {
            snprintf(timeBuf, sizeof(timeBuf), "!TIME");
            lv_obj_set_style_text_color(mTimeLabel, colorAmber(), LV_PART_MAIN);
        }
        else
        {
            formatTime(state.pump.timeZone, state.pump.timestamp, timeBuf, sizeof(timeBuf));
            lv_obj_set_style_text_color(mTimeLabel, colorTextPrimary(), LV_PART_MAIN);
        }
        lv_label_set_text(mTimeLabel, timeBuf);

        char resBuf[20];
        if (!state.hasPumpState)
        {
            snprintf(resBuf, sizeof(resBuf), "---U");
            lv_obj_set_style_text_color(mReservoirLabel, colorTextMuted(), LV_PART_MAIN);
        }
        else if (!state.pump.reservoirAttached)
        {
            snprintf(resBuf, sizeof(resBuf), "No res");
            lv_obj_set_style_text_font(mReservoirLabel, fontXs(), 0);
            lv_obj_set_style_text_color(mReservoirLabel, colorRed(), LV_PART_MAIN);
        }
        else if (!state.pump.reservoirLevelKnown)
        {
            snprintf(resBuf, sizeof(resBuf), "? U");
            lv_obj_set_style_text_color(mReservoirLabel, colorAmber(), LV_PART_MAIN);
        }
        else
        {
            const int units = static_cast<int>(state.pump.reservoirLevelUnits + 0.5f);
            snprintf(resBuf, sizeof(resBuf), "%dU", units);
            const lv_color_t resColor = (units <= 20) ? colorRed() : ((units <= 50) ? colorAmber() : colorTextMuted());
            lv_obj_set_style_text_color(mReservoirLabel, resColor, LV_PART_MAIN);
        }
        lv_label_set_text(mReservoirLabel, resBuf);
        updatePower(state);
    }

    void MainScreen::updatePower(const HmiState &state)
    {
        char batBuf[16];
        if (!state.hasBatteryState || !state.battery.batteryValid)
        {
            snprintf(batBuf, sizeof(batBuf), "--%%");
            lv_obj_set_style_text_color(mBatteryLabel, colorTextMuted(), LV_PART_MAIN);
        }
        else
        {
            const bool charging = (state.battery.chargeState == ChargeState::CHARGING);
            snprintf(batBuf, sizeof(batBuf), "%s%u%%", charging ? LV_SYMBOL_CHARGE : "",
                     static_cast<unsigned>(state.battery.socPercent));
            lv_color_t batColor = colorTextMuted();
            if (state.battery.level == BatteryLevel::CRITICAL)
            {
                batColor = colorRed();
            }
            else if (state.battery.level == BatteryLevel::LOW)
            {
                batColor = colorAmber();
            }
            lv_obj_set_style_text_color(mBatteryLabel, batColor, LV_PART_MAIN);
        }
        lv_label_set_text(mBatteryLabel, batBuf);

        char iconBuf[16];
        const bool usb = state.pump.usbConnected || state.battery.usbConnected;
        if (state.flightMode)
        {
            snprintf(iconBuf, sizeof(iconBuf), usb ? LV_SYMBOL_USB " FLT" : "FLT");
            lv_obj_set_style_text_color(mIconsLabel, colorAmber(), LV_PART_MAIN);
        }
        else if (usb && state.btConnected)
        {
            snprintf(iconBuf, sizeof(iconBuf), LV_SYMBOL_USB " " LV_SYMBOL_BLUETOOTH);
            lv_obj_set_style_text_color(mIconsLabel, colorAmber(), LV_PART_MAIN);
        }
        else if (usb)
        {
            snprintf(iconBuf, sizeof(iconBuf), LV_SYMBOL_USB);
            lv_obj_set_style_text_color(mIconsLabel, colorAmber(), LV_PART_MAIN);
        }
        else if (state.btConnected)
        {
            snprintf(iconBuf, sizeof(iconBuf), LV_SYMBOL_BLUETOOTH);
            lv_obj_set_style_text_color(mIconsLabel, colorTextMuted(), LV_PART_MAIN);
        }
        else
        {
            iconBuf[0] = '\0';
        }
        lv_label_set_text(mIconsLabel, iconBuf);
    }

    void MainScreen::drawAutoLoop(lv_event_t *event)
    {
        auto *layer = lv_event_get_layer(event);
        auto *icon = lv_event_get_target_obj(event);
        if (!layer || !icon)
        {
            return;
        }
        lv_area_t box;
        lv_obj_get_coords(icon, &box);
        lv_draw_arc_dsc_t loop;
        lv_draw_arc_dsc_init(&loop);
        loop.color = colorGreen();
        loop.center = {box.x1 + 8, box.y1 + 9};
        loop.radius = 7;
        loop.width = 2;
        loop.start_angle = 330;
        loop.end_angle = 270;
        lv_draw_arc(layer, &loop);

        // AAPS-style return arrow at the upper right of the loop.
        lv_draw_line_dsc_t head;
        lv_draw_line_dsc_init(&head);
        head.color = loop.color;
        head.width = 2;
        head.p1.x = box.x1 + 10;
        head.p1.y = box.y1 + 3;
        head.p2.x = box.x1 + 15;
        head.p2.y = box.y1 + 4;
        lv_draw_line(layer, &head);
        head.p2.x = box.x1 + 10;
        head.p2.y = box.y1 + 8;
        lv_draw_line(layer, &head);
    }

    void MainScreen::drawInsulinIcons(lv_event_t *event)
    {
        auto *self = static_cast<MainScreen *>(lv_event_get_user_data(event));
        auto *layer = lv_event_get_layer(event);
        if (!self || !self->mRoot || !layer)
        {
            return;
        }
        lv_area_t box;
        lv_obj_get_coords(self->mRoot, &box);
        auto rect = [&](int x, int y, int w, int h, lv_color_t color, int radius = 0) {
            lv_draw_rect_dsc_t dsc;
            lv_draw_rect_dsc_init(&dsc);
            dsc.bg_color = color;
            dsc.bg_opa = LV_OPA_COVER;
            dsc.radius = radius;
            const lv_area_t area{box.x1 + x, box.y1 + y, box.x1 + x + w - 1, box.y1 + y + h - 1};
            lv_draw_rect(layer, &dsc, &area);
        };
        // Cartridge with a narrow neck and a plunger at the base.
        rect(53, 1, 4, 3, colorTextMuted());
        rect(50, 4, 10, 10, colorTextMuted(), 2);
        rect(52, 6, 6, 6, colorBg());
        rect(50, 15, 10, 1, colorTextMuted());
        // Insulin drop inside a time ring.
        const auto blue = lv_color_hex(0x49A6FF);
        rect(107, 1, 15, 15, blue, LV_RADIUS_CIRCLE);
        rect(109, 3, 11, 11, colorBg(), LV_RADIUS_CIRCLE);
        rect(114, 5, 1, 2, blue);
        rect(113, 7, 3, 2, blue);
        rect(112, 8, 5, 4, blue, 2);
    }

    void MainScreen::drawTrend(lv_event_t *event)
    {
        auto *self = static_cast<MainScreen *>(lv_event_get_user_data(event));
        auto *layer = lv_event_get_layer(event);
        if (!self || self->mTrend == BgTrend::UNKNOWN || !layer)
        {
            return;
        }
        lv_area_t box;
        lv_obj_get_coords(self->mTrendArrow, &box);
        lv_draw_line_dsc_t line;
        lv_draw_line_dsc_init(&line);
        line.width = 2;
        line.color = lv_obj_get_style_text_color(self->mBgLabel, LV_PART_MAIN);
        line.round_start = line.round_end = 1;
        auto stroke = [&](int x, int y, int endX, int endY) {
            line.p1.x = box.x1 + x;
            line.p1.y = box.y1 + y;
            line.p2.x = box.x1 + endX;
            line.p2.y = box.y1 + endY;
            lv_draw_line(layer, &line);
        };
        const auto trend = self->mTrend;
        const int direction = (trend < BgTrend::FLAT) ? 1 : -1;
        if (trend == BgTrend::FLAT)
        {
            stroke(3, 10, 18, 10);
            stroke(13, 5, 18, 10);
            stroke(13, 15, 18, 10);
        }
        else if (trend == BgTrend::SLIGHT_UP || trend == BgTrend::SLIGHT_DOWN)
        {
            const int tip = 10 + direction * 6;
            stroke(4, 20 - tip, 16, tip);
            stroke(9, tip, 16, tip);
            stroke(16, 10 - direction, 16, tip);
        }
        else
        {
            const bool twice = (trend == BgTrend::DOUBLE_UP || trend == BgTrend::DOUBLE_DOWN);
            for (int i = 0; i < (twice ? 2 : 1); ++i)
            {
                const int x = twice ? (6 + 11 * i) : 10;
                const int tip = 10 + direction * 7;
                stroke(x, 20 - tip, x, tip);
                stroke(x - 4, tip - direction * 4, x, tip);
                stroke(x + 4, tip - direction * 4, x, tip);
            }
        }
    }

    void MainScreen::positionGlucose(const AidDisplayState &aid)
    {
        lv_obj_set_style_text_font(mBgLabel, fontXl(), 0);
        lv_obj_set_style_text_letter_space(mBgLabel, 0, 0);
        if (aid.cgmValid)
        {
            constexpr int START_X = 2;
            constexpr int END_X = 89;
            const auto *font = fontGlucose();
            lv_point_t size{};
            const char *text = lv_label_get_text(mBgLabel);
            lv_text_get_size(&size, text, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
            if (aid.bgAgeMinutes > 99U)
            {
                lv_label_set_text(mAgeLabel, ">99'");
            }
            else
            {
                lv_label_set_text_fmt(mAgeLabel, "%u'", static_cast<unsigned>(aid.bgAgeMinutes));
            }
            lv_obj_set_style_text_color(mAgeLabel, colorTextPrimary(), 0);
            lv_point_t ageSize{};
            lv_text_get_size(&ageSize, lv_label_get_text(mAgeLabel), fontXs(), 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
            const int column = std::max(24, ageSize.x + 2);
            const int available = END_X - START_X - column;
            if (size.x > available)
            {
                lv_text_get_size(&size, text, font, -2, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
                if (size.x <= available)
                {
                    lv_obj_set_style_text_letter_space(mBgLabel, -2, 0);
                }
                else
                {
                    font = fontXl();
                    lv_text_get_size(&size, text, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
                }
            }
            const int x = START_X + (available - size.x) / 2;
            lv_obj_set_style_text_font(mBgLabel, font, 0);
            lv_obj_set_pos(mBgLabel, x, 36 - size.y / 2);
            lv_obj_set_pos(mTrendArrow, x + size.x + (column - 24) / 2, 17);
            lv_obj_align_to(mAgeLabel, mTrendArrow, LV_ALIGN_OUT_BOTTOM_MID, 0, 0);
            return;
        }
        lv_obj_set_style_text_color(mAgeLabel, colorTextMuted(), 0);
        lv_obj_set_pos(mBgLabel, 4, 17);
        lv_obj_align_to(mTrendArrow, mBgLabel, LV_ALIGN_OUT_RIGHT_MID, 2, 0);
        lv_label_set_text(mAgeLabel, "No CGM");
        lv_obj_set_pos(mAgeLabel, 5, 41);
    }

    void MainScreen::updateGlucose(const AidDisplayState &aid)
    {
        if (aid.cgmValid)
        {
            char value[16];
            snprintf(value, sizeof(value), "%.1f", static_cast<double>(aid.bgMmolL));
            lv_label_set_text(mBgLabel, value);
            lv_obj_set_style_text_color(mBgLabel,
                                        aid.bgMmolL < BG_LOW / 10.f    ? colorRed()
                                        : aid.bgMmolL > BG_HIGH / 10.f ? colorAmber()
                                                                       : colorGreen(),
                                        0);
        }
        else
        {
            lv_label_set_text(mBgLabel, "--");
            lv_obj_set_style_text_color(mBgLabel, colorTextMuted(), 0);
        }
        mTrend = aid.cgmValid ? aid.trend : BgTrend::UNKNOWN;
        positionGlucose(aid);
        lv_obj_invalidate(mTrendArrow);

        if (!mBgSeries || !mLowSeries || !mHighSeries)
        {
            return;
        }
        lv_chart_set_all_values(mBgChart, mBgSeries, LV_CHART_POINT_NONE);
        lv_chart_set_all_values(mBgChart, mLowSeries, LV_CHART_POINT_NONE);
        lv_chart_set_all_values(mBgChart, mHighSeries, LV_CHART_POINT_NONE);

        const size_t count = std::min<size_t>(aid.bgHistoryCount, AidDisplayState::MAX_BG_HISTORY_POINTS);
        mPlotMax = 160;
        for (size_t i = 0U; i < count; ++i)
        {
            const int32_t value = aid.bgHistoryDeciMmol[i];
            mPlotMax = std::max(mPlotMax, value);
            auto *series = (value < BG_LOW) ? mLowSeries : ((value > BG_HIGH) ? mHighSeries : mBgSeries);
            lv_chart_set_series_value_by_id(mBgChart, series, AidDisplayState::MAX_BG_HISTORY_POINTS - count + i,
                                            value);
        }
        lv_chart_set_axis_range(mBgChart, LV_CHART_AXIS_PRIMARY_Y, 0, mPlotMax);
        lv_obj_set_style_size(mBgChart, 3, 3, LV_PART_INDICATOR);
        lv_chart_set_series_color(mBgChart, mBgSeries, colorTextPrimary());
        lv_chart_refresh(mBgChart);
    }

    void MainScreen::updatePrimaryZone(const HmiState &state)
    {
        const bool paired = state.aid.sensorPaired || state.aid.mode != AidMode::NONE;
        for (auto *obj : {mBgLabel, mAgeLabel, mTrendArrow, mBgChart})
        {
            lv_obj_set_hidden(obj, !paired);
        }
        if (paired)
        {
            updateGlucose(state.aid);
        }
        lv_obj_set_hidden(mProgressBar, true);
        lv_obj_set_hidden(mSubLabel, paired);
        lv_obj_set_pos(mBadgeLabel, 4, paired ? 57 : 22);
        lv_obj_set_pos(mHeroLabel, paired ? 94 : 105, paired ? 57 : 17);
        lv_obj_set_pos(mSubLabel, 4, 56);
        lv_obj_set_style_text_font(mHeroLabel, paired ? fontSm() : fontXl(), 0);
        lv_obj_set_style_text_color(mHeroLabel, colorTextPrimary(), 0);
        lv_obj_set_style_text_color(mBadgeLabel, colorViolet(), 0);
        lv_obj_set_style_text_font(mBadgeLabel, fontSm(), 0);
        lv_obj_set_width(mBadgeLabel, LV_SIZE_CONTENT);
        lv_label_set_text(mHeroLabel, "");

        const auto mode = state.pump.activeMode;
        if (mode == PumpActiveMode::DELIVERING_BOLUS || mode == PumpActiveMode::PRIMING ||
            mode == PumpActiveMode::RETRACTING || mode == PumpActiveMode::CALIBRATING)
        {
            updateDelivery(state, paired);
            return;
        }

        const auto topAlarm = state.highestActiveAlarm();
        const bool criticalAlarm = topAlarm.has_value() && topAlarm->severity == AlarmSeverity::CRITICAL;
        const bool fault = state.pump.faultLockout || mode == PumpActiveMode::FAULT_LOCKOUT;
        const bool clock = state.pump.clockJumpLatched;
        const bool noZone = state.hasPumpState && !state.pump.timeZone.isValid();
        const bool usb = state.pump.usbConnected;
        const bool stopped = state.pump.therapyStopped;
        if (fault || criticalAlarm || !state.hasPumpState || !state.pump.deliveryReady)
        {
            const char *reason = fault                    ? "Fault lockout"
                                 : criticalAlarm          ? topAlarm->title
                                 : stopped                ? "Stopped"
                                 : clock                  ? "Clock changed"
                                 : noZone                 ? "Set time zone"
                                 : usb                    ? "USB lock"
                                 : !state.hasPumpState    ? "Pump unavailable"
                                 : !state.pump.calibrated ? "Not calibrated"
                                 : !state.pump.primed     ? "Unprimed"
                                                          : "Not ready";
            lv_label_set_text(mBadgeLabel, reason);
            lv_obj_set_style_text_color(mBadgeLabel, (fault || criticalAlarm) ? colorRed() : colorAmber(), 0);
            if (!paired)
            {
                lv_label_set_text(mSubLabel, fault                ? "Menu > Alerts"
                                             : criticalAlarm      ? topAlarm->action
                                             : stopped            ? "Menu > Therapy"
                                             : clock || noZone    ? "Menu > Alerts"
                                             : usb                ? "Unplug USB-C"
                                             : state.hasPumpState ? "Menu > Reservoir"
                                                                  : "");
                lv_obj_set_style_text_font(mBadgeLabel, fontXl(), 0);
                lv_obj_set_hidden(mSubLabel, false);
            }
            return;
        }
        updateRate(state, paired);
    }

    void MainScreen::updateRate(const HmiState &state, bool paired)
    {
        const bool tbr = state.pump.activeTbr.active;
        const bool suspended = (state.aid.mode == AidMode::SUSPENDED);
        lv_obj_set_style_text_font(mBadgeLabel, (paired && (tbr || suspended)) ? fontXs() : fontSm(), 0);
        if (paired && state.pump.effectiveBasalRateUph >= 10.f)
        {
            lv_obj_set_style_text_font(mHeroLabel, fontXs(), 0);
        }

        char text[48];
        if (tbr && !suspended)
        {
            char rem[16];
            formatRemainingMinutes(state.pump.timestamp, state.pump.activeTbr.endTimestamp, rem, sizeof(rem));
            lv_label_set_text(mBadgeLabel, rem);
            lv_obj_set_style_text_color(mBadgeLabel, colorTextMuted(), 0);
            lv_obj_set_style_text_color(mHeroLabel, colorViolet(), 0);
            if (paired)
            {
                lv_obj_set_pos(mHeroLabel, 4, 57);
                lv_obj_set_pos(mBadgeLabel, 80, 58);
            }
            snprintf(text, sizeof(text), "Sched %.2f U/h", static_cast<double>(state.pump.scheduledBasalRateUph));
        }
        else
        {
            if (suspended)
            {
                lv_label_set_text(mBadgeLabel, "Suspended");
                lv_obj_set_style_text_color(mBadgeLabel, colorAmber(), 0);
            }
            else
            {
                lv_label_set_text(mBadgeLabel, "");
                if (paired)
                {
                    lv_obj_set_pos(mHeroLabel, 4, 57);
                }
            }
            char time[12];
            formatTime(state.pump.timeZone, state.lastBolusTimestamp, time, sizeof(time));
            snprintf(text, sizeof(text), "Last %.2fU @ %s", static_cast<double>(state.lastBolusUnits), time);
            if (!state.hasLastBolus)
            {
                text[0] = '\0';
            }
        }
        lv_label_set_text(mSubLabel, text);
        snprintf(text, sizeof(text), "%.2f U/h", static_cast<double>(state.pump.effectiveBasalRateUph));
        lv_label_set_text(mHeroLabel, text);
    }

    void MainScreen::updateDelivery(const HmiState &state, bool paired)
    {
        const auto mode = state.pump.activeMode;
        if (mode == PumpActiveMode::CALIBRATING)
        {
            const uint8_t pct =
                state.hasCalibrationProgress ? std::min<uint8_t>(state.calibrationProgress.percent, 100U) : 0U;
            char text[28];
            snprintf(text, sizeof(text), "Calibrating %u%%", static_cast<unsigned>(pct));
            lv_label_set_text(mBadgeLabel, "");
            lv_label_set_text(mHeroLabel, text);
            lv_obj_set_style_text_font(mHeroLabel, paired ? fontXs() : fontSm(), 0);
            lv_obj_set_pos(mHeroLabel, 4, paired ? 55 : 22);
            lv_label_set_text(mSubLabel, paired ? "" : "Stop to abort");
            lv_obj_set_pos(mSubLabel, 4, 42);
            lv_obj_set_size(mProgressBar, 150, paired ? 3 : 6);
            lv_obj_set_pos(mProgressBar, 5, paired ? 71 : 62);
            lv_bar_set_value(mProgressBar, static_cast<int32_t>(pct), LV_ANIM_OFF);
            lv_obj_set_hidden(mProgressBar, false);
            return;
        }
        if (mode != PumpActiveMode::DELIVERING_BOLUS)
        {
            lv_label_set_text(mBadgeLabel, (mode == PumpActiveMode::PRIMING) ? "Priming" : "Retracting");
            lv_label_set_text(mSubLabel, "Stop to abort");
            return;
        }
        lv_label_set_text(mBadgeLabel, "Delivering");
        lv_label_set_text(mSubLabel, "");
        if (!state.hasBolusProgress || state.bolusProgress.completed)
        {
            return;
        }
        const double delivered = state.bolusProgress.deliveredAmount;
        const double requested = state.bolusProgress.requestedAmount;
        if (!(requested > 0.0 && delivered >= 0.0))
        {
            return;
        }
        char text[40];
        snprintf(text, sizeof(text), "%.2f / %.2f U", delivered, requested);
        lv_label_set_text(mBadgeLabel, "");
        lv_label_set_text(mHeroLabel, text);
        lv_obj_set_style_text_font(mHeroLabel, paired ? fontXs() : fontXl(), 0);
        lv_obj_set_pos(mHeroLabel, 4, paired ? 55 : 20);
        lv_obj_set_pos(mBadgeLabel, 4, paired ? 54 : 24);
        lv_obj_set_size(mProgressBar, 150, paired ? 3 : 6);
        lv_obj_set_pos(mProgressBar, 5, paired ? 71 : 62);
        lv_bar_set_value(mProgressBar, static_cast<int32_t>(std::clamp(delivered * 100.0 / requested, 0.0, 100.0)),
                         LV_ANIM_OFF);
        lv_obj_set_hidden(mProgressBar, false);
    }

    void MainScreen::updateActionButtons(const HmiState &state)
    {
        const PumpActiveMode mode = state.pump.activeMode;
        const bool activeDelivery = (mode == PumpActiveMode::DELIVERING_BOLUS || mode == PumpActiveMode::PRIMING ||
                                     mode == PumpActiveMode::RETRACTING || mode == PumpActiveMode::CALIBRATING);
        const bool blocked = !activeDelivery && state.isBolusBlocked();
        // A lockout removes Bolus from encoder navigation, but must never hide an active Stop.
        if (blocked != mBlocked)
        {
            mBlocked = blocked;
            if (blocked)
            {
                lv_group_focus_obj(mMenuBtn);
            }
            lv_obj_set_hidden(mPrimaryBtn, blocked);
        }

        if (activeDelivery != mPrimaryActionIsStop)
        {
            mPrimaryActionIsStop = activeDelivery;
            if (mPrimaryActionIsStop)
            {
                lv_label_set_text(mPrimaryBtnLabel, "Stop");
                styleActionButton(mPrimaryBtn, true);
                // Leave a pixel between the descender in "Stop" and the focus border.
                lv_obj_align(mPrimaryBtnLabel, LV_ALIGN_CENTER, 0, -1);
                lv_group_focus_obj(mPrimaryBtn);
            }
            else
            {
                lv_label_set_text(mPrimaryBtnLabel, "Bolus");
                styleActionButton(mPrimaryBtn, false);
                lv_obj_center(mPrimaryBtnLabel);
            }
        }

        lv_obj_set_size(mPrimaryBtn, 58, 19);
        lv_obj_set_size(mMenuBtn, 58, 19);
        lv_obj_set_pos(mPrimaryBtn, 161, 56);
        lv_obj_set_pos(mMenuBtn, 223, 56);
    }

    void MainScreen::formatTime(const TimeZoneSetting &timeZone, time_t ts, char *buf, size_t bufSize)
    {
        if (ts <= 0 || !timeZone.isValid())
        {
            snprintf(buf, bufSize, "--:--");
            return;
        }
        const CivilTime local = local_time::fromUtc(timeZone.zone(), ts);
        snprintf(buf, bufSize, "%02u:%02u", static_cast<unsigned>(local.hour), static_cast<unsigned>(local.minute));
    }

    void MainScreen::formatRemainingMinutes(time_t now, time_t endTs, char *buf, size_t bufSize)
    {
        const uint16_t remMin = computeRemainingMinutes(now, endTs, TempBasalRate::MAX_DURATION_MINUTES);
        formatDurationMinutes(remMin, buf, bufSize, false);
    }
} // namespace hmi_ui
