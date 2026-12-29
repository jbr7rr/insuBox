#include "HoldConfirmScreen.h"
#include "UiTheme.h"

#include <algorithm>

namespace hmi_ui
{
    lv_color_t HoldConfirmScreen::toneColor(HoldConfirmTone tone)
    {
        switch (tone)
        {
        case HoldConfirmTone::WARNING:
            return colorAmber();
        case HoldConfirmTone::DANGER:
            return colorRed();
        case HoldConfirmTone::NORMAL:
        default:
            return colorViolet();
        }
    }

    void HoldConfirmScreen::create(lv_obj_t *parent, const HoldConfirmConfig &config,
                                   const HoldConfirmCallbacks &callbacks)
    {
        reset();
        if (parent == nullptr)
        {
            return;
        }

        mCallbacks = callbacks;
        mHoldDurationMs = (config.holdDurationMs > 0U) ? config.holdDurationMs : DEFAULT_HOLD_DURATION_MS;
        mHolding = false;
        mConfirmed = false;

        const lv_color_t accent = toneColor(config.tone);

        mRoot = lv_obj_create(parent);
        lv_obj_remove_style_all(mRoot);
        lv_obj_set_size(mRoot, DISPLAY_WIDTH, DISPLAY_HEIGHT);
        lv_obj_set_pos(mRoot, 0, 0);
        lv_obj_set_style_bg_color(mRoot, colorBg(), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(mRoot, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_width(mRoot, 1, LV_PART_MAIN);
        lv_obj_set_style_border_color(mRoot, accent, LV_PART_MAIN);
        lv_obj_set_scrollable(mRoot, false);

        lv_obj_add_event_cb(
            mRoot,
            [](lv_event_t *e) {
                auto *self = static_cast<HoldConfirmScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->reset();
                }
            },
            LV_EVENT_DELETE, this);

        // Title line
        lv_obj_t *titleLabel = lv_label_create(mRoot);
        lv_label_set_text(titleLabel, (config.title != nullptr) ? config.title : "Confirm");
        lv_obj_set_style_text_font(titleLabel, fontSm(), LV_PART_MAIN);
        lv_obj_set_style_text_color(titleLabel, accent, LV_PART_MAIN);
        lv_obj_set_width(titleLabel, DISPLAY_WIDTH - 16);
        lv_label_set_long_mode(titleLabel, LV_LABEL_LONG_DOT);
        lv_obj_set_pos(titleLabel, 8, 5);

        // Warning / instruction subtitle
        lv_obj_t *subLabel = lv_label_create(mRoot);
        lv_label_set_text(subLabel, (config.subtitle != nullptr) ? config.subtitle : "Hold ENTER 1.5s");
        lv_obj_set_style_text_font(subLabel, fontXs(), LV_PART_MAIN);
        lv_obj_set_style_text_color(subLabel, colorTextPrimary(), LV_PART_MAIN);
        lv_obj_set_width(subLabel, DISPLAY_WIDTH - 16);
        lv_label_set_long_mode(subLabel, LV_LABEL_LONG_DOT);
        lv_obj_set_pos(subLabel, 8, 25);

        // Live hold fill bar
        mProgressBar = lv_bar_create(mRoot);
        lv_obj_set_size(mProgressBar, 128, 16);
        lv_obj_set_pos(mProgressBar, 8, 49);
        lv_bar_set_range(mProgressBar, 0, 100);
        lv_bar_set_value(mProgressBar, 0, LV_ANIM_OFF);
        lv_obj_set_style_bg_color(mProgressBar, colorSurface(), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(mProgressBar, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_width(mProgressBar, 1, LV_PART_MAIN);
        lv_obj_set_style_border_color(mProgressBar, colorDivider(), LV_PART_MAIN);
        lv_obj_set_style_radius(mProgressBar, 4, LV_PART_MAIN);
        lv_obj_set_style_bg_color(mProgressBar, accent, LV_PART_INDICATOR);
        lv_obj_set_style_radius(mProgressBar, 3, LV_PART_INDICATOR);

        // Hold button (focused by default)
        mHoldBtn = lv_button_create(mRoot);
        styleActionButton(mHoldBtn, config.tone == HoldConfirmTone::DANGER);
        lv_obj_set_style_border_color(mHoldBtn, accent, LV_STATE_FOCUSED);
        lv_obj_set_style_text_color(mHoldBtn, accent, LV_STATE_FOCUSED);
        lv_obj_set_size(mHoldBtn, ACTION_BTN_WIDTH, ACTION_BTN_HEIGHT);
        lv_obj_set_pos(mHoldBtn, 142, 45);
        lv_obj_t *holdLabel = lv_label_create(mHoldBtn);
        lv_label_set_text(holdLabel, "Hold");
        lv_obj_center(holdLabel);

        // Cancel button
        mCancelBtn = lv_button_create(mRoot);
        styleActionButton(mCancelBtn, false);
        lv_obj_set_size(mCancelBtn, ACTION_BTN_WIDTH, ACTION_BTN_HEIGHT);
        lv_obj_set_pos(mCancelBtn, ACTION_COL_X, 45);
        lv_obj_t *cancelLabel = lv_label_create(mCancelBtn);
        lv_label_set_text(cancelLabel, "Cancel");
        lv_obj_center(cancelLabel);

        lv_obj_add_event_cb(
            mHoldBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<HoldConfirmScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->startHold();
                }
            },
            LV_EVENT_PRESSED, this);

        auto cancelHoldCb = [](lv_event_t *e) {
            auto *self = static_cast<HoldConfirmScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->cancelHold();
            }
        };
        lv_obj_add_event_cb(mHoldBtn, cancelHoldCb, LV_EVENT_RELEASED, this);
        lv_obj_add_event_cb(mHoldBtn, cancelHoldCb, LV_EVENT_PRESS_LOST, this);
        lv_obj_add_event_cb(mHoldBtn, cancelHoldCb, LV_EVENT_DEFOCUSED, this);

        lv_obj_add_event_cb(
            mCancelBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<HoldConfirmScreen *>(lv_event_get_user_data(e));
                if (self != nullptr && self->mCallbacks.onCancel != nullptr)
                {
                    self->mCallbacks.onCancel(self->mCallbacks.userData);
                }
            },
            LV_EVENT_CLICKED, this);

        lv_group_focus_obj(mHoldBtn);
        lv_group_set_editing(lv_group_get_default(), false);
    }

    void HoldConfirmScreen::reset()
    {
        deleteTimer();
        mRoot = nullptr;
        mProgressBar = nullptr;
        mHoldBtn = nullptr;
        mCancelBtn = nullptr;
        mHolding = false;
        mConfirmed = false;
    }

    int32_t HoldConfirmScreen::progressPercent() const
    {
        if (mProgressBar == nullptr)
        {
            return 0;
        }
        return lv_bar_get_value(mProgressBar);
    }

    void HoldConfirmScreen::setPreviewProgress(int32_t percent)
    {
        if (mProgressBar != nullptr)
        {
            lv_bar_set_value(mProgressBar, std::clamp<int32_t>(percent, 0, 100), LV_ANIM_OFF);
        }
    }

    void HoldConfirmScreen::startHold()
    {
        if (mConfirmed || mProgressBar == nullptr)
        {
            return;
        }
        if (mCallbacks.isEnterStillHeld != nullptr && !mCallbacks.isEnterStillHeld(mCallbacks.userData))
        {
            return;
        }
        mHolding = true;
        mHoldStartTick = lv_tick_get();
        lv_bar_set_value(mProgressBar, 0, LV_ANIM_OFF);
        if (mHoldTimer == nullptr)
        {
            mHoldTimer = lv_timer_create(
                [](lv_timer_t *timer) {
                    auto *self = static_cast<HoldConfirmScreen *>(lv_timer_get_user_data(timer));
                    if (self != nullptr)
                    {
                        self->tickHold();
                    }
                },
                25U, this);
        }
    }

    void HoldConfirmScreen::cancelHold()
    {
        if (mConfirmed)
        {
            return;
        }
        mHolding = false;
        deleteTimer();
        if (mProgressBar != nullptr)
        {
            lv_bar_set_value(mProgressBar, 0, LV_ANIM_OFF);
        }
    }

    void HoldConfirmScreen::tickHold()
    {
        if (!mHolding || mConfirmed || mProgressBar == nullptr)
        {
            return;
        }

        if (mCallbacks.isEnterStillHeld != nullptr && !mCallbacks.isEnterStillHeld(mCallbacks.userData))
        {
            cancelHold();
            return;
        }

        const uint32_t elapsed = lv_tick_elaps(mHoldStartTick);
        const uint32_t pct = std::min<uint32_t>(100U, (elapsed * 100U) / mHoldDurationMs);
        lv_bar_set_value(mProgressBar, static_cast<int32_t>(pct), LV_ANIM_OFF);

        if (elapsed >= mHoldDurationMs)
        {
            mHolding = false;
            mConfirmed = true;
            deleteTimer();
            auto cb = mCallbacks.onConfirmed;
            void *ud = mCallbacks.userData;
            if (cb != nullptr)
            {
                cb(ud);
            }
        }
    }

    void HoldConfirmScreen::deleteTimer()
    {
        if (mHoldTimer != nullptr)
        {
            lv_timer_delete(mHoldTimer);
            mHoldTimer = nullptr;
        }
    }
} // namespace hmi_ui
