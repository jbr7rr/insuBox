#include "PairPhoneScreen.h"

#include "PairingText.h"
#include "SettingsWidgets.h"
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
        mBackBtn = createSettingsHeader(mStatusView, this, "Phone Pairing", [](lv_event_t *e) {
            auto *self = static_cast<PairPhoneScreen *>(lv_event_get_user_data(e));
            if (self != nullptr && self->mCallbacks.onBack != nullptr)
            {
                self->mCallbacks.onBack(self->mCallbacks.userData);
            }
        });
    }

    void PairPhoneScreen::createStatus()
    {
        mStatusLabel = createText(mStatusView, "", fontSm(), colorTextPrimary());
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

        createAnswerButton("Accept", ACTION_TOP_Y, [](lv_event_t *e) {
            auto *self = static_cast<PairPhoneScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->answerPasskey(true);
            }
        });
        lv_obj_t *rejectBtn = createAnswerButton("Reject", ACTION_BOT_Y, [](lv_event_t *e) {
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
        return createActionBtn(mPasskeyView, text, false, ACTION_COL_X, y, ACTION_BTN_WIDTH, ACTION_BTN_HEIGHT, clickCb,
                               this);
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
