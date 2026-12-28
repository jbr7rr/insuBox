#include "PairPhoneScreen.h"

#include "PairingText.h"
#include "UiTheme.h"

namespace hmi_ui
{
    namespace
    {
        lv_obj_t *createFullScreen(lv_obj_t *parent)
        {
            lv_obj_t *view = lv_obj_create(parent);
            lv_obj_remove_style_all(view);
            lv_obj_set_size(view, DISPLAY_WIDTH, DISPLAY_HEIGHT);
            lv_obj_set_pos(view, 0, 0);
            lv_obj_set_style_bg_color(view, colorBg(), LV_PART_MAIN);
            lv_obj_set_style_bg_opa(view, LV_OPA_COVER, LV_PART_MAIN);
            lv_obj_set_scrollable(view, false);
            return view;
        }

        lv_obj_t *createText(lv_obj_t *parent, const char *text, const lv_font_t *font, lv_color_t color)
        {
            lv_obj_t *label = lv_label_create(parent);
            lv_label_set_text(label, text);
            lv_obj_set_style_text_font(label, font, LV_PART_MAIN);
            lv_obj_set_style_text_color(label, color, LV_PART_MAIN);
            return label;
        }

        lv_color_t statusColor(BtPairingState state)
        {
            switch (state)
            {
            case BtPairingState::SUCCEEDED:
                return colorGreen();
            case BtPairingState::FAILED:
                return colorAmber();
            default:
                return colorTextPrimary();
            }
        }
    } // namespace

    void PairPhoneScreen::create(lv_obj_t *parent, const PairPhoneCallbacks &callbacks)
    {
        if (parent == nullptr || callbacks.onBack == nullptr || callbacks.onPasskeyAnswer == nullptr)
        {
            return;
        }
        reset();
        mCallbacks = callbacks;

        mRoot = createFullScreen(parent);
        mStatusView = createFullScreen(mRoot);
        createHeader();
        createStatus();

        mTimer = lv_timer_create(
            [](lv_timer_t *timer) {
                auto *self = static_cast<PairPhoneScreen *>(lv_timer_get_user_data(timer));
                if (self != nullptr)
                {
                    self->refresh();
                }
            },
            REFRESH_MS, this);
        lv_group_focus_obj(mBackBtn);
        lv_group_set_editing(lv_group_get_default(), false);
    }

    void PairPhoneScreen::createHeader()
    {
        // Same header as the menu, Status and Settings pages.
        lv_obj_t *header = lv_obj_create(mStatusView);
        lv_obj_set_size(header, DISPLAY_WIDTH - 4, LV_SIZE_CONTENT);
        lv_obj_set_pos(header, 2, 2);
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

        mBackBtn = lv_button_create(header);
        styleFlatMenuButton(mBackBtn);
        lv_obj_set_style_pad_hor(mBackBtn, 6, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(mBackBtn, 1, LV_PART_MAIN);
        lv_label_set_text(lv_label_create(mBackBtn), LV_SYMBOL_LEFT);
        lv_obj_add_event_cb(
            mBackBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<PairPhoneScreen *>(lv_event_get_user_data(e));
                if (self != nullptr && self->mCallbacks.onBack != nullptr)
                {
                    self->mCallbacks.onBack(self->mCallbacks.userData);
                }
            },
            LV_EVENT_CLICKED, this);

        lv_obj_t *title = lv_label_create(header);
        lv_label_set_text(title, "Pair phone");
        lv_obj_set_style_text_color(title, colorViolet(), LV_PART_MAIN);
    }

    void PairPhoneScreen::createStatus()
    {
        mStatusLabel = createText(mStatusView, "", fontMd(), colorTextPrimary());
        lv_obj_set_pos(mStatusLabel, 8, 31);
        mDetailLabel = createText(mStatusView, "", fontXs(), colorTextMuted());
        lv_obj_set_pos(mDetailLabel, 8, 54);
        mCountdownLabel = createText(mStatusView, "", fontXl(), colorViolet());
        lv_obj_align(mCountdownLabel, LV_ALIGN_TOP_RIGHT, -8, 36);
    }

    void PairPhoneScreen::reset()
    {
        if (mTimer != nullptr)
        {
            lv_timer_delete(mTimer);
            mTimer = nullptr;
        }
        mRoot = nullptr;
        mStatusView = nullptr;
        mBackBtn = nullptr;
        mStatusLabel = nullptr;
        mDetailLabel = nullptr;
        mCountdownLabel = nullptr;
        mPasskeyView = nullptr;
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
        if (mStatusLabel == nullptr || mDetailLabel == nullptr || mCountdownLabel == nullptr)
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

        const uint32_t remainingSec = (remainingMs + 999U) / 1000U;
        const PairingText text = pairingText(mState, remainingSec, mReplacesPhone);
        lv_label_set_text(mStatusLabel, text.status);
        lv_obj_set_style_text_color(mStatusLabel, statusColor(mState), LV_PART_MAIN);
        lv_label_set_text(mDetailLabel, text.detail);

        char countdown[16] = {};
        formatCountdown(countdown, sizeof(countdown), remainingSec);
        lv_label_set_text(mCountdownLabel, countdown);
    }

    bool PairPhoneScreen::showPasskey(uint32_t passkey)
    {
        char digits[7] = {};
        if (mRoot == nullptr || !formatPasskey(digits, sizeof(digits), passkey))
        {
            return false;
        }
        hidePasskey();

        // Hidden widgets cannot be reached with the buttons.
        lv_obj_set_hidden(mStatusView, true);
        mPasskeyView = createFullScreen(mRoot);
        lv_obj_set_pos(createText(mPasskeyView, "PAIR PHONE", fontXs(), colorViolet()), 8, 4);
        lv_obj_set_pos(createText(mPasskeyView, digits, fontGlucose(), colorTextPrimary()), 8, 20);
        lv_obj_set_pos(createText(mPasskeyView, "Same number on phone?", fontXs(), colorTextMuted()), 8, 58);

        createAnswerButton("Accept", 6, [](lv_event_t *e) {
            auto *self = static_cast<PairPhoneScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->answerPasskey(true);
            }
        });
        lv_obj_t *rejectBtn = createAnswerButton("Reject", 42, [](lv_event_t *e) {
            auto *self = static_cast<PairPhoneScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->answerPasskey(false);
            }
        });
        lv_group_focus_obj(rejectBtn);
        return true;
    }

    lv_obj_t *PairPhoneScreen::createAnswerButton(const char *text, int32_t y, lv_event_cb_t clickCb)
    {
        lv_obj_t *button = lv_button_create(mPasskeyView);
        styleActionButton(button, false);
        lv_obj_set_size(button, 68, 28);
        lv_obj_set_pos(button, 208, y);
        lv_obj_t *label = lv_label_create(button);
        lv_label_set_text(label, text);
        lv_obj_center(label);
        lv_obj_add_event_cb(button, clickCb, LV_EVENT_CLICKED, this);
        return button;
    }

    void PairPhoneScreen::answerPasskey(bool accept)
    {
        if (mPasskeyView == nullptr)
        {
            return;
        }
        hidePasskey();
        if (mCallbacks.onPasskeyAnswer != nullptr)
        {
            mCallbacks.onPasskeyAnswer(mCallbacks.userData, accept);
        }
    }

    void PairPhoneScreen::hidePasskey()
    {
        if (mPasskeyView == nullptr)
        {
            return;
        }
        lv_obj_t *view = mPasskeyView;
        mPasskeyView = nullptr;
        lv_obj_set_hidden(mStatusView, false);
        lv_group_focus_obj(mBackBtn);
        lv_obj_delete(view);
    }

    const char *PairPhoneScreen::statusText() const
    {
        return (mStatusLabel != nullptr) ? lv_label_get_text(mStatusLabel) : "";
    }

    const char *PairPhoneScreen::countdownText() const
    {
        return (mCountdownLabel != nullptr) ? lv_label_get_text(mCountdownLabel) : "";
    }
} // namespace hmi_ui
