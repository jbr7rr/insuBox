#include "StatusScreen.h"
#include "SafetyLimitsScreen.h"
#include "UiTheme.h"

#include <cstdio>

#if __has_include(<app_version.h>)
#include <app_version.h>
#endif

namespace hmi_ui
{
    namespace
    {
        bool sStatusStylesInit = false;
        lv_style_t sRowStyle{};
        lv_style_t sRowFocusStyle{};
        lv_style_t sKeyStyle{};
        lv_style_t sValStyle{};

        void ensureStatusStyles()
        {
            if (sStatusStylesInit)
            {
                return;
            }
            sStatusStylesInit = true;

            lv_style_init(&sRowStyle);
            lv_style_set_bg_opa(&sRowStyle, LV_OPA_TRANSP);
            lv_style_set_shadow_opa(&sRowStyle, LV_OPA_TRANSP);
            lv_style_set_border_width(&sRowStyle, 0);
            lv_style_set_radius(&sRowStyle, 4);
            lv_style_set_pad_hor(&sRowStyle, 8);
            lv_style_set_pad_ver(&sRowStyle, 3);
            lv_style_set_layout(&sRowStyle, LV_LAYOUT_FLEX);
            lv_style_set_flex_flow(&sRowStyle, LV_FLEX_FLOW_ROW);
            lv_style_set_flex_main_place(&sRowStyle, LV_FLEX_ALIGN_SPACE_BETWEEN);
            lv_style_set_flex_cross_place(&sRowStyle, LV_FLEX_ALIGN_CENTER);
            lv_style_set_flex_track_place(&sRowStyle, LV_FLEX_ALIGN_CENTER);

            lv_style_init(&sRowFocusStyle);
            lv_style_set_bg_opa(&sRowFocusStyle, LV_OPA_30);
            lv_style_set_bg_color(&sRowFocusStyle, colorAccent());
            lv_style_set_outline_width(&sRowFocusStyle, 1);
            lv_style_set_outline_color(&sRowFocusStyle, colorViolet());
            lv_style_set_outline_pad(&sRowFocusStyle, 0);

            lv_style_init(&sKeyStyle);
            lv_style_set_text_font(&sKeyStyle, fontSm());
            lv_style_set_text_color(&sKeyStyle, colorTextMuted());

            lv_style_init(&sValStyle);
            lv_style_set_text_font(&sValStyle, fontSm());
            lv_style_set_text_color(&sValStyle, colorTextPrimary());
        }
    } // namespace

    const char *StatusScreen::firmwareVersionString()
    {
#ifdef APP_VERSION_STRING
        return "v" APP_VERSION_STRING;
#else
        return "v0.1.0-dev";
#endif
    }

    float StatusScreen::computeTotalDailyBasal(const BasalProfile &profile)
    {
        if (profile.segmentCount == 0U || profile.segmentCount > BasalProfile::MAX_SEGMENTS)
        {
            return 0.0f;
        }
        float total = 0.0f;
        for (uint8_t i = 0U; i < profile.segmentCount; ++i)
        {
            const uint16_t startMin = profile.segments[i].startMinuteOfDay;
            const uint16_t endMin = (i + 1U < profile.segmentCount) ? profile.segments[i + 1U].startMinuteOfDay
                                                                    : BasalProfile::MINUTES_PER_DAY;
            if (endMin > startMin)
            {
                const float hours = static_cast<float>(endMin - startMin) / 60.0f;
                total += profile.segments[i].rateUph * hours;
            }
        }
        return total;
    }

    void StatusScreen::create(lv_obj_t *parent, const HmiState &state, const StatusScreenCallbacks &callbacks)
    {
        if (parent == nullptr)
        {
            return;
        }
        ensureStatusStyles();
        mCallbacks = callbacks;

        mRoot = lv_obj_create(parent);
        lv_obj_set_size(mRoot, DISPLAY_WIDTH, DISPLAY_HEIGHT);
        lv_obj_set_style_bg_color(mRoot, colorBg(), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(mRoot, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_width(mRoot, 0, LV_PART_MAIN);
        lv_obj_set_style_radius(mRoot, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_all(mRoot, 2, LV_PART_MAIN);
        lv_obj_set_style_pad_gap(mRoot, 2, LV_PART_MAIN);
        lv_obj_set_flex_flow(mRoot, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_scrollable(mRoot, false);

        lv_obj_t *header = lv_obj_create(mRoot);
        lv_obj_set_size(header, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(header, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_border_width(header, 1, LV_PART_MAIN);
        lv_obj_set_style_border_side(header, LV_BORDER_SIDE_BOTTOM, LV_PART_MAIN);
        lv_obj_set_style_border_color(header, colorDivider(), LV_PART_MAIN);
        lv_obj_set_style_radius(header, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_hor(header, 4, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(header, 1, LV_PART_MAIN);
        lv_obj_set_style_pad_gap(header, 6, LV_PART_MAIN);
        lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(header, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_scrollable(header, false);

        lv_obj_t *backBtn = lv_button_create(header);
        styleFlatMenuButton(backBtn);
        lv_obj_set_style_pad_hor(backBtn, 6, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(backBtn, 1, LV_PART_MAIN);
        lv_label_set_text(lv_label_create(backBtn), LV_SYMBOL_LEFT);
        lv_obj_add_event_cb(
            backBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<StatusScreen *>(lv_event_get_user_data(e));
                if (self != nullptr && self->mCallbacks.onClose != nullptr)
                {
                    self->mCallbacks.onClose(self->mCallbacks.userData);
                }
            },
            LV_EVENT_CLICKED, this);

        lv_obj_t *title = lv_label_create(header);
        lv_label_set_text(title, "Status / History");
        lv_obj_set_style_text_font(title, fontSm(), LV_PART_MAIN);
        lv_obj_set_style_text_color(title, colorViolet(), LV_PART_MAIN);

        lv_obj_t *list = lv_obj_create(mRoot);
        lv_obj_set_width(list, lv_pct(100));
        lv_obj_set_flex_grow(list, 1);
        lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_border_width(list, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_all(list, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_gap(list, 2, LV_PART_MAIN);
        lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_scroll_dir(list, LV_DIR_VER);

        lv_obj_t *firstRow = addInfoRow(list, "Last Hour", &mHourlyValue);
        addInfoRow(list, "Daily Basal", &mTdbValue);
        addInfoRow(list, "Reservoir", &mReservoirValue);
        addInfoRow(list, "Battery", &mBatteryValue);
        addInfoRow(list, "Profile", &mProfileValue);
        addInfoRow(list, "Firmware", &mFwValue);

        if (lv_group_get_default() != nullptr)
        {
            lv_group_set_editing(lv_group_get_default(), false);
        }
        if (firstRow != nullptr)
        {
            lv_group_focus_obj(firstRow);
        }

        update(state);
    }

    lv_obj_t *StatusScreen::addInfoRow(lv_obj_t *list, const char *labelText, lv_obj_t **outValueLabel)
    {
        lv_obj_t *row = lv_button_create(list);
        lv_obj_remove_style_all(row);
        lv_obj_add_style(row, &sRowStyle, LV_PART_MAIN);
        lv_obj_add_style(row, &sRowFocusStyle, LV_PART_MAIN | LV_STATE_FOCUSED);
        lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_scroll_on_focus(row, true);

        lv_obj_t *key = lv_label_create(row);
        lv_obj_add_style(key, &sKeyStyle, LV_PART_MAIN);
        lv_label_set_text(key, labelText);

        lv_obj_t *val = lv_label_create(row);
        lv_obj_add_style(val, &sValStyle, LV_PART_MAIN);
        lv_label_set_text(val, "--");
        if (outValueLabel != nullptr)
        {
            *outValueLabel = val;
        }

        lv_obj_add_event_cb(
            row,
            [](lv_event_t *e) {
                auto *self = static_cast<StatusScreen *>(lv_event_get_user_data(e));
                if (self != nullptr && self->mCallbacks.onClose != nullptr)
                {
                    self->mCallbacks.onClose(self->mCallbacks.userData);
                }
            },
            LV_EVENT_CLICKED, this);
        return row;
    }

    void StatusScreen::update(const HmiState &state)
    {
        if (mRoot == nullptr)
        {
            return;
        }
        char buf[32];

        if (mHourlyValue != nullptr)
        {
            if (state.hasPumpState)
            {
                snprintf(buf, sizeof(buf), "%.2f / %.1f U", static_cast<double>(state.pump.deliveredLastHourUnits),
                         static_cast<double>(state.pump.safetyLimits.maxHourlyDeliveryUnits));
                lv_label_set_text(mHourlyValue, buf);
            }
            else
            {
                lv_label_set_text(mHourlyValue, "--");
            }
        }

        if (mTdbValue != nullptr)
        {
            if (state.hasPumpState)
            {
                snprintf(buf, sizeof(buf), "%.2f U/d",
                         static_cast<double>(computeTotalDailyBasal(state.pump.basalProfile)));
                lv_label_set_text(mTdbValue, buf);
            }
            else
            {
                lv_label_set_text(mTdbValue, "--");
            }
        }

        if (mReservoirValue != nullptr)
        {
            if (!state.hasPumpState)
            {
                lv_label_set_text(mReservoirValue, "--");
            }
            else if (!state.pump.reservoirAttached)
            {
                lv_label_set_text(mReservoirValue, "Detached");
            }
            else if (!state.pump.reservoirLevelKnown)
            {
                lv_label_set_text(mReservoirValue, "Unknown");
            }
            else
            {
                snprintf(buf, sizeof(buf), "%.1f U", static_cast<double>(state.pump.reservoirLevelUnits));
                lv_label_set_text(mReservoirValue, buf);
            }
        }

        if (mBatteryValue != nullptr)
        {
            if (state.hasBatteryState)
            {
                snprintf(buf, sizeof(buf), "%u%% (%u mV)", static_cast<unsigned>(state.battery.socPercent),
                         static_cast<unsigned>(state.battery.voltageMv));
                lv_label_set_text(mBatteryValue, buf);
            }
            else
            {
                lv_label_set_text(mBatteryValue, "--");
            }
        }

        if (mProfileValue != nullptr)
        {
            lv_label_set_text(
                mProfileValue,
                state.hasPumpState ? SafetyLimitsScreen::patientTypeLabel(state.pump.safetyLimits.patientType) : "--");
        }

        if (mFwValue != nullptr)
        {
            lv_label_set_text(mFwValue, firmwareVersionString());
        }
    }

    void StatusScreen::reset()
    {
        mRoot = nullptr;
        mHourlyValue = nullptr;
        mTdbValue = nullptr;
        mReservoirValue = nullptr;
        mBatteryValue = nullptr;
        mProfileValue = nullptr;
        mFwValue = nullptr;
    }
} // namespace hmi_ui
