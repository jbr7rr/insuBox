#include "PairPhoneScreen.h"

#include "PairingText.h"
#include "UiTheme.h"

namespace hmi_ui
{
    void PairPhoneScreen::create(lv_obj_t *parent, const PairPhoneCallbacks &callbacks)
    {
        if (parent == nullptr || callbacks.onBack == nullptr)
        {
            return;
        }
        reset();
        mCallbacks = callbacks;

        mRoot = lv_obj_create(parent);
        lv_obj_set_size(mRoot, lv_pct(100), lv_pct(100));
        lv_obj_set_style_bg_color(mRoot, colorBg(), LV_PART_MAIN);
        lv_obj_set_style_border_width(mRoot, 0, LV_PART_MAIN);
        lv_obj_set_style_radius(mRoot, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_all(mRoot, 4, LV_PART_MAIN);
        lv_obj_set_scrollable(mRoot, false);

        lv_obj_t *backBtn = lv_button_create(mRoot);
        styleFlatMenuButton(backBtn);
        lv_label_set_text(lv_label_create(backBtn), LV_SYMBOL_LEFT);
        lv_obj_align(backBtn, LV_ALIGN_TOP_LEFT, 0, 0);
        lv_obj_add_event_cb(
            backBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<PairPhoneScreen *>(lv_event_get_user_data(e));
                if (self != nullptr && self->mCallbacks.onBack != nullptr)
                {
                    self->mCallbacks.onBack(self->mCallbacks.userData);
                }
            },
            LV_EVENT_CLICKED, this);

        lv_obj_t *title = lv_label_create(mRoot);
        lv_label_set_text(title, "Pair phone");
        lv_obj_set_style_text_color(title, colorViolet(), LV_PART_MAIN);
        lv_obj_align_to(title, backBtn, LV_ALIGN_OUT_RIGHT_MID, 8, 0);

        mStatusLabel = lv_label_create(mRoot);
        lv_label_set_text(mStatusLabel, "");
        lv_obj_set_style_text_color(mStatusLabel, colorTextPrimary(), LV_PART_MAIN);
        lv_obj_align(mStatusLabel, LV_ALIGN_BOTTOM_LEFT, 4, 0);

        mTimer = lv_timer_create(
            [](lv_timer_t *timer) {
                auto *self = static_cast<PairPhoneScreen *>(lv_timer_get_user_data(timer));
                if (self != nullptr)
                {
                    self->refresh();
                }
            },
            REFRESH_MS, this);
        lv_group_focus_obj(backBtn);
        lv_group_set_editing(lv_group_get_default(), false);
    }

    void PairPhoneScreen::reset()
    {
        if (mTimer != nullptr)
        {
            lv_timer_delete(mTimer);
            mTimer = nullptr;
        }
        mRoot = nullptr;
        mStatusLabel = nullptr;
        mState = BtPairingState::CLOSED;
        mWindowMs = 0U;
        mReplacesPhone = false;
    }

    void PairPhoneScreen::update(BtPairingState state, uint32_t remainingSec, bool hasBondedPhone)
    {
        if (mStatusLabel == nullptr)
        {
            return;
        }
        if (state == BtPairingState::OPEN)
        {
            mReplacesPhone = hasBondedPhone;
        }
        mState = state;
        mWindowMs = remainingSec * 1000U;
        mUpdatedTick = lv_tick_get();
        refresh();
    }

    void PairPhoneScreen::refresh()
    {
        if (mStatusLabel == nullptr)
        {
            return;
        }
        const uint32_t elapsedMs = lv_tick_elaps(mUpdatedTick);
        const uint32_t remainingMs = (elapsedMs < mWindowMs) ? (mWindowMs - elapsedMs) : 0U;
        if (remainingMs > 0U && lv_display_get_default() != nullptr)
        {
            // The display timeout leaves this page, which would close the pairing window.
            lv_display_trigger_activity(nullptr);
        }

        char text[64] = {};
        formatPairingStatus(text, sizeof(text), mState, (remainingMs + 999U) / 1000U, mReplacesPhone);
        lv_label_set_text(mStatusLabel, text);
    }

    const char *PairPhoneScreen::statusText() const
    {
        return (mStatusLabel != nullptr) ? lv_label_get_text(mStatusLabel) : "";
    }
} // namespace hmi_ui
