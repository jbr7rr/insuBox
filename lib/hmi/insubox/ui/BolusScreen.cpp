#include "BolusScreen.h"
#include "UiTheme.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace hmi_ui
{
    int32_t BolusScreen::resolveMaxCentiUnits(const HmiState &state)
    {
        float maxU = DEFAULT_MAX_SINGLE_BOLUS;
        if (state.hasPumpState && std::isfinite(state.pump.safetyLimits.maxSingleBolusUnits) &&
            state.pump.safetyLimits.maxSingleBolusUnits > 0.0f)
        {
            maxU = std::min(state.pump.safetyLimits.maxSingleBolusUnits, SafetyLimits::HARD_MAX_SINGLE_BOLUS_U);
        }
        const int32_t centi = static_cast<int32_t>(std::floor((maxU * 100.0f) + 0.5f));
        return std::max<int32_t>(1, centi);
    }

    void BolusScreen::create(lv_obj_t *parent, const HmiState &state, const BolusScreenCallbacks &callbacks)
    {
        reset();
        if (parent == nullptr)
        {
            return;
        }

        mCallbacks = callbacks;
        mMaxCentiUnits = resolveMaxCentiUnits(state);
        mDeliveredLastHour = state.hasPumpState ? state.pump.deliveredLastHourUnits : 0.0f;
        mMaxHourlyUnits = (state.hasPumpState && state.pump.safetyLimits.maxHourlyDeliveryUnits > 0.0f)
                              ? state.pump.safetyLimits.maxHourlyDeliveryUnits
                              : SafetyLimits{}.maxHourlyDeliveryUnits;

        mRoot = lv_obj_create(parent);
        lv_obj_remove_style_all(mRoot);
        lv_obj_set_size(mRoot, DISPLAY_WIDTH, DISPLAY_HEIGHT);
        lv_obj_set_pos(mRoot, 0, 0);
        lv_obj_set_style_bg_color(mRoot, colorBg(), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(mRoot, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_scrollable(mRoot, false);

        lv_obj_add_event_cb(
            mRoot,
            [](lv_event_t *e) {
                auto *self = static_cast<BolusScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->reset();
                }
            },
            LV_EVENT_DELETE, this);

        // Header row: BOLUS title
        lv_obj_t *titleLabel = lv_label_create(mRoot);
        lv_label_set_text(titleLabel, "BOLUS");
        lv_obj_set_style_text_font(titleLabel, fontXs(), LV_PART_MAIN);
        lv_obj_set_style_text_color(titleLabel, colorViolet(), LV_PART_MAIN);
        lv_obj_set_pos(titleLabel, 8, 4);

        // Spinbox (digit-by-digit encoder selection starting at 1.00 U digit, rollover strictly disabled)
        mSpinbox = lv_spinbox_create(mRoot);
        lv_spinbox_set_range(mSpinbox, 0, mMaxCentiUnits);
        lv_spinbox_set_rollover(mSpinbox, false);
        lv_spinbox_set_digit_format(mSpinbox, 4, 2);
        lv_spinbox_set_cursor_pos(mSpinbox, 2);
        lv_spinbox_set_value(mSpinbox, 0);
        lv_obj_set_size(mSpinbox, 108, 34);
        lv_obj_set_pos(mSpinbox, 8, 20);
        lv_obj_set_style_bg_color(mSpinbox, colorSurface(), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(mSpinbox, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_width(mSpinbox, 2, LV_PART_MAIN);
        lv_obj_set_style_border_color(mSpinbox, colorDivider(), LV_PART_MAIN);
        lv_obj_set_style_border_color(mSpinbox, colorViolet(), LV_PART_MAIN | LV_STATE_FOCUSED);
        lv_obj_set_style_border_color(mSpinbox, colorCyan(), LV_PART_MAIN | LV_STATE_EDITED);
        lv_obj_set_style_radius(mSpinbox, 4, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(mSpinbox, 3, LV_PART_MAIN);
        lv_obj_set_style_pad_hor(mSpinbox, 8, LV_PART_MAIN);
        lv_obj_set_style_text_font(mSpinbox, fontXl(), LV_PART_MAIN);
        lv_obj_set_style_text_color(mSpinbox, colorTextPrimary(), LV_PART_MAIN);
        lv_obj_set_style_bg_color(mSpinbox, colorViolet(), LV_PART_CURSOR);
        lv_obj_set_style_bg_opa(mSpinbox, LV_OPA_COVER, LV_PART_CURSOR);
        lv_obj_set_style_text_color(mSpinbox, colorBg(), LV_PART_CURSOR);

        lv_obj_t *unitLabel = lv_label_create(mRoot);
        lv_label_set_text(unitLabel, "U");
        lv_obj_set_style_text_font(unitLabel, fontLg(), LV_PART_MAIN);
        lv_obj_set_style_text_color(unitLabel, colorViolet(), LV_PART_MAIN);
        lv_obj_set_pos(unitLabel, 122, 27);

        // Dynamic limit warning below entry (hidden unless near hourly or single-bolus cap)
        mLimitLabel = lv_label_create(mRoot);
        lv_obj_set_style_text_font(mLimitLabel, fontXs(), LV_PART_MAIN);
        lv_obj_set_pos(mLimitLabel, 8, 58);
        lv_obj_set_hidden(mLimitLabel, true);

        lv_obj_add_event_cb(
            mSpinbox,
            [](lv_event_t *e) {
                auto *self = static_cast<BolusScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->updateLimitWarning();
                }
            },
            LV_EVENT_VALUE_CHANGED, this);

        updateLimitWarning();

        // Right-side action column
        mNextBtn = lv_button_create(mRoot);
        styleActionButton(mNextBtn, false);
        lv_obj_set_size(mNextBtn, 68, 28);
        lv_obj_set_pos(mNextBtn, 208, 6);
        lv_obj_t *nextLabel = lv_label_create(mNextBtn);
        lv_label_set_text(nextLabel, "Next");
        lv_obj_center(nextLabel);

        mCancelBtn = lv_button_create(mRoot);
        styleActionButton(mCancelBtn, false);
        lv_obj_set_size(mCancelBtn, 68, 28);
        lv_obj_set_pos(mCancelBtn, 208, 42);
        lv_obj_t *cancelLabel = lv_label_create(mCancelBtn);
        lv_label_set_text(cancelLabel, "Cancel");
        lv_obj_center(cancelLabel);

        lv_obj_add_event_cb(
            mNextBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<BolusScreen *>(lv_event_get_user_data(e));
                if (self == nullptr)
                {
                    return;
                }
                const float units = self->getValueUnits();
                if (units <= 0.0f)
                {
                    if (self->mSpinbox != nullptr)
                    {
                        lv_group_focus_obj(self->mSpinbox);
                        lv_group_set_editing(lv_group_get_default(), true);
                    }
                    return;
                }
                if (self->mCallbacks.onNext != nullptr)
                {
                    self->mCallbacks.onNext(self->mCallbacks.userData, units);
                }
            },
            LV_EVENT_CLICKED, this);

        lv_obj_add_event_cb(
            mCancelBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<BolusScreen *>(lv_event_get_user_data(e));
                if (self != nullptr && self->mCallbacks.onCancel != nullptr)
                {
                    self->mCallbacks.onCancel(self->mCallbacks.userData);
                }
            },
            LV_EVENT_CLICKED, this);

        lv_group_focus_obj(mSpinbox);
        lv_group_set_editing(lv_group_get_default(), true);
    }

    void BolusScreen::reset()
    {
        mRoot = nullptr;
        mSpinbox = nullptr;
        mLimitLabel = nullptr;
        mNextBtn = nullptr;
        mCancelBtn = nullptr;
    }

    bool BolusScreen::isLimitWarningVisible() const
    {
        if (mLimitLabel == nullptr)
        {
            return false;
        }
        return !lv_obj_is_hidden(mLimitLabel);
    }

    void BolusScreen::updateLimitWarning()
    {
        if (mLimitLabel == nullptr)
        {
            return;
        }

        const float selected = getValueUnits();
        const float projected1h = mDeliveredLastHour + selected;
        const float maxSingle = maxUnits();
        const bool overHourly = projected1h > (mMaxHourlyUnits + 0.005f);
        const bool nearHourly = projected1h >= (mMaxHourlyUnits * 0.8f);
        const bool nearSingle = selected >= (maxSingle * 0.8f);

        if (!nearHourly && !nearSingle)
        {
            lv_obj_set_hidden(mLimitLabel, true);
            return;
        }

        char buf[36];
        if (nearHourly)
        {
            snprintf(buf, sizeof(buf), "1h: %.1f / %.1f U", static_cast<double>(projected1h),
                     static_cast<double>(mMaxHourlyUnits));
            lv_obj_set_style_text_color(mLimitLabel, overHourly ? colorRed() : colorAmber(), LV_PART_MAIN);
        }
        else
        {
            snprintf(buf, sizeof(buf), "Max bolus: %.2f U", static_cast<double>(maxSingle));
            lv_obj_set_style_text_color(mLimitLabel, colorAmber(), LV_PART_MAIN);
        }
        lv_label_set_text(mLimitLabel, buf);
        lv_obj_set_hidden(mLimitLabel, false);
    }

    float BolusScreen::getValueUnits() const
    {
        if (mSpinbox == nullptr)
        {
            return 0.0f;
        }
        return static_cast<float>(lv_spinbox_get_value(mSpinbox)) / 100.0f;
    }

    void BolusScreen::setValueUnits(float units)
    {
        if (mSpinbox == nullptr)
        {
            return;
        }
        int32_t centi = static_cast<int32_t>(std::floor((units * 100.0f) + 0.5f));
        centi = std::clamp(centi, 0, mMaxCentiUnits);
        lv_spinbox_set_value(mSpinbox, centi);
        updateLimitWarning();
    }
} // namespace hmi_ui
