#include "SettingsScreen.h"
#include "SettingsWidgets.h"
#include "UiTheme.h"

#include <cstdio>

namespace hmi_ui
{

    void SettingsScreen::create(lv_obj_t *parent, const HmiState &state, const SettingsScreenCallbacks &callbacks)
    {
        mParent = parent;
        mState = state;
        mCallbacks = callbacks;
        mPreserveModalFocus = false;
        mViewMode = ViewMode::MENU;
        rebuildView();
    }

    void SettingsScreen::updateState(const HmiState &state, bool preserveModalFocus)
    {
        mState = state;
        mPreserveModalFocus = preserveModalFocus;
        if (mRoot == nullptr)
        {
            return;
        }
        if (mViewMode == ViewMode::MENU)
        {
            refreshMenuLabels();
        }
        else if (mViewMode == ViewMode::USB_DFU_STATUS)
        {
            refreshDfuStatusLabels();
        }
    }

    void SettingsScreen::reset()
    {
        mParent = nullptr;
        mRoot = nullptr;
        mChimeValueLabel = nullptr;
        mTimeoutValueLabel = nullptr;
        mDfuStatusTitle = nullptr;
        mDfuStatusDetail = nullptr;
        mDfuRetryBtn = nullptr;
        mPrimaryBtn = nullptr;
    }

    void SettingsScreen::rebuildView()
    {
        if (mParent == nullptr)
        {
            return;
        }
        if (mRoot == nullptr)
        {
            mRoot = lv_obj_create(mParent);
            lv_obj_set_size(mRoot, DISPLAY_WIDTH, DISPLAY_HEIGHT);
            lv_obj_set_style_bg_color(mRoot, colorBg(), LV_PART_MAIN);
            lv_obj_set_style_bg_opa(mRoot, LV_OPA_COVER, LV_PART_MAIN);
            lv_obj_set_style_border_width(mRoot, 0, LV_PART_MAIN);
            lv_obj_set_style_radius(mRoot, 0, LV_PART_MAIN);
            lv_obj_set_style_pad_all(mRoot, 2, LV_PART_MAIN);
            lv_obj_set_style_pad_gap(mRoot, 2, LV_PART_MAIN);
            lv_obj_set_flex_flow(mRoot, LV_FLEX_FLOW_COLUMN);
            lv_obj_set_scrollable(mRoot, false);
        }
        else
        {
            lv_obj_clean(mRoot);
        }

        mChimeValueLabel = nullptr;
        mTimeoutValueLabel = nullptr;
        mDfuStatusTitle = nullptr;
        mDfuStatusDetail = nullptr;
        mDfuRetryBtn = nullptr;
        mPrimaryBtn = nullptr;

        if (!mPreserveModalFocus && lv_group_get_default() != nullptr)
        {
            lv_group_set_editing(lv_group_get_default(), false);
        }

        switch (mViewMode)
        {
        case ViewMode::MENU:
            buildMenuView();
            break;
        case ViewMode::USB_DFU_CONFIRM:
            buildUsbDfuConfirmView();
            break;
        case ViewMode::USB_DFU_STATUS:
            buildUsbDfuStatusView();
            break;
        case ViewMode::DISPLAY_TIMEOUT:
            buildDisplayTimeoutView();
            break;
        }
    }

    void SettingsScreen::buildMenuView()
    {
        createSettingsHeader(mRoot, this, "Settings", [](lv_event_t *e) {
            auto *self = static_cast<SettingsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr && self->mCallbacks.onClose != nullptr)
            {
                self->mCallbacks.onClose(self->mCallbacks.userData);
            }
        });

        lv_obj_t *list = createScrollList(mRoot);

        lv_obj_t *dtRow = addSettingsRow(list, this, "Time & Time Zone", LV_SYMBOL_RIGHT, [](lv_event_t *e) {
            auto *self = static_cast<SettingsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr && self->mCallbacks.onOpenTime != nullptr)
            {
                self->mCallbacks.onOpenTime(self->mCallbacks.userData);
            }
        });

        addSettingsRow(list, this, "USB Update Mode", LV_SYMBOL_RIGHT, [](lv_event_t *e) {
            auto *self = static_cast<SettingsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->mViewMode = ViewMode::USB_DFU_CONFIRM;
                self->rebuildView();
            }
        });

        addSettingsRow(
            list, this, "Sounds", mState.hmiChimesMuted ? "Alarms only" : "All ON",
            [](lv_event_t *e) {
                auto *self = static_cast<SettingsScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->mState.hmiChimesMuted = !self->mState.hmiChimesMuted;
                    self->refreshMenuLabels();
                    if (self->mCallbacks.onSetHmiChimesMuted != nullptr)
                    {
                        self->mCallbacks.onSetHmiChimesMuted(self->mCallbacks.userData, self->mState.hmiChimesMuted);
                    }
                }
            },
            &mChimeValueLabel);

        char timeoutBuf[16];
        snprintf(timeoutBuf, sizeof(timeoutBuf), "%us", static_cast<unsigned>(mState.displayTimeoutSec));
        addSettingsRow(
            list, this, "Screen Timeout", timeoutBuf,
            [](lv_event_t *e) {
                auto *self = static_cast<SettingsScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->mViewMode = ViewMode::DISPLAY_TIMEOUT;
                    self->rebuildView();
                }
            },
            &mTimeoutValueLabel);

        if (!mPreserveModalFocus && dtRow != nullptr)
        {
            lv_group_focus_obj(dtRow);
        }
    }

    void SettingsScreen::refreshMenuLabels()
    {
        if (mChimeValueLabel != nullptr)
        {
            lv_label_set_text(mChimeValueLabel, mState.hmiChimesMuted ? "Alarms only" : "All ON");
        }
        if (mTimeoutValueLabel != nullptr)
        {
            char buf[16];
            snprintf(buf, sizeof(buf), "%us", static_cast<unsigned>(mState.displayTimeoutSec));
            lv_label_set_text(mTimeoutValueLabel, buf);
        }
    }

    void SettingsScreen::buildUsbDfuConfirmView()
    {
        lv_obj_t *backBtn = createSettingsHeader(mRoot, this, "USB Update Mode", [](lv_event_t *e) {
            auto *self = static_cast<SettingsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->mViewMode = ViewMode::MENU;
                self->rebuildView();
            }
        });

        if (!mState.updateModeSupported)
        {
            lv_obj_t *title = lv_label_create(mRoot);
            lv_label_set_text(title, "Not supported");
            lv_obj_set_style_text_font(title, fontSm(), LV_PART_MAIN);
            lv_obj_set_style_text_color(title, colorAmber(), LV_PART_MAIN);
            lv_obj_set_style_pad_hor(title, 6, LV_PART_MAIN);

            lv_obj_t *detail = lv_label_create(mRoot);
            lv_label_set_text(detail, "USB DFU unavailable on target");
            lv_obj_set_style_text_font(detail, fontXs(), LV_PART_MAIN);
            lv_obj_set_style_text_color(detail, colorTextMuted(), LV_PART_MAIN);
            lv_obj_set_style_pad_hor(detail, 6, LV_PART_MAIN);

            mPrimaryBtn = backBtn;
            if (!mPreserveModalFocus && backBtn != nullptr)
            {
                lv_group_focus_obj(backBtn);
            }
            return;
        }

        const bool usbReady =
            mState.hasPumpState && mState.pump.usbConnected &&
            (mState.pump.activeMode == PumpActiveMode::IDLE || mState.pump.activeMode == PumpActiveMode::FAULT_LOCKOUT);
        lv_obj_t *info = lv_label_create(mRoot);
        lv_label_set_text(info, usbReady ? "USB-C connected. Start DFU?" : "Connect USB-C & stop delivery");
        lv_obj_set_style_text_font(info, fontXs(), LV_PART_MAIN);
        lv_obj_set_style_text_color(info, usbReady ? colorGreen() : colorAmber(), LV_PART_MAIN);
        lv_obj_set_style_pad_hor(info, 6, LV_PART_MAIN);

        lv_obj_t *btnRow = lv_obj_create(mRoot);
        lv_obj_set_size(btnRow, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(btnRow, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_border_width(btnRow, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_all(btnRow, 2, LV_PART_MAIN);
        lv_obj_set_style_pad_gap(btnRow, 10, LV_PART_MAIN);
        lv_obj_set_flex_flow(btnRow, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(btnRow, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_scrollable(btnRow, false);

        mPrimaryBtn = lv_button_create(btnRow);
        styleActionButton(mPrimaryBtn, false);
        lv_obj_set_style_pad_hor(mPrimaryBtn, 12, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(mPrimaryBtn, 3, LV_PART_MAIN);
        lv_label_set_text(lv_label_create(mPrimaryBtn), "Enter DFU");
        lv_obj_add_event_cb(
            mPrimaryBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<SettingsScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->mDfuRequestSeq = self->mState.updateModeSequence;
                    self->mViewMode = ViewMode::USB_DFU_STATUS;
                    self->rebuildView();
                    if (self->mCallbacks.onEnterUpdateMode != nullptr)
                    {
                        self->mCallbacks.onEnterUpdateMode(self->mCallbacks.userData);
                    }
                }
            },
            LV_EVENT_CLICKED, this);

        lv_obj_t *cancelBtn = lv_button_create(btnRow);
        styleActionButton(cancelBtn, false);
        lv_obj_set_style_pad_hor(cancelBtn, 12, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(cancelBtn, 3, LV_PART_MAIN);
        lv_label_set_text(lv_label_create(cancelBtn), "Cancel");
        lv_obj_add_event_cb(
            cancelBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<SettingsScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->mViewMode = ViewMode::MENU;
                    self->rebuildView();
                }
            },
            LV_EVENT_CLICKED, this);

        if (!mPreserveModalFocus)
        {
            lv_group_focus_obj(mPrimaryBtn);
        }
    }

    void SettingsScreen::buildUsbDfuStatusView()
    {
        lv_obj_t *backBtn = createSettingsHeader(mRoot, this, "USB Update Mode", [](lv_event_t *e) {
            auto *self = static_cast<SettingsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->mViewMode = ViewMode::MENU;
                self->rebuildView();
            }
        });

        lv_obj_t *body = lv_obj_create(mRoot);
        lv_obj_set_size(body, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_grow(body, 1);
        lv_obj_set_style_bg_opa(body, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_border_width(body, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_hor(body, 6, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(body, 2, LV_PART_MAIN);
        lv_obj_set_style_pad_gap(body, 6, LV_PART_MAIN);
        lv_obj_set_flex_flow(body, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(body, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_scrollable(body, false);

        lv_obj_t *textCol = lv_obj_create(body);
        lv_obj_set_size(textCol, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_flex_grow(textCol, 1);
        lv_obj_set_style_bg_opa(textCol, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_border_width(textCol, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_all(textCol, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_gap(textCol, 1, LV_PART_MAIN);
        lv_obj_set_flex_flow(textCol, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_scrollable(textCol, false);

        mDfuStatusTitle = lv_label_create(textCol);
        lv_obj_set_style_text_font(mDfuStatusTitle, fontSm(), LV_PART_MAIN);

        mDfuStatusDetail = lv_label_create(textCol);
        lv_obj_set_style_text_font(mDfuStatusDetail, fontXs(), LV_PART_MAIN);
        lv_obj_set_style_text_color(mDfuStatusDetail, colorTextMuted(), LV_PART_MAIN);

        mDfuRetryBtn = lv_button_create(body);
        styleActionButton(mDfuRetryBtn, false);
        lv_obj_set_style_pad_hor(mDfuRetryBtn, 10, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(mDfuRetryBtn, 3, LV_PART_MAIN);
        lv_label_set_text(lv_label_create(mDfuRetryBtn), "Retry");
        lv_obj_add_event_cb(
            mDfuRetryBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<SettingsScreen *>(lv_event_get_user_data(e));
                if (self != nullptr && self->mCallbacks.onEnterUpdateMode != nullptr)
                {
                    self->mDfuRequestSeq = self->mState.updateModeSequence;
                    self->refreshDfuStatusLabels();
                    self->mCallbacks.onEnterUpdateMode(self->mCallbacks.userData);
                }
            },
            LV_EVENT_CLICKED, this);

        mPrimaryBtn = backBtn;
        refreshDfuStatusLabels();

        if (!mPreserveModalFocus && backBtn != nullptr)
        {
            lv_group_focus_obj(backBtn);
        }
    }

    void SettingsScreen::refreshDfuStatusLabels()
    {
        if (mDfuStatusTitle == nullptr || mDfuStatusDetail == nullptr || mDfuRetryBtn == nullptr)
        {
            return;
        }
        const bool hasResponse = (mState.updateModeSequence != mDfuRequestSeq) || mState.updateModeActive;
        if (!hasResponse)
        {
            lv_label_set_text(mDfuStatusTitle, "Starting USB Update...");
            lv_obj_set_style_text_color(mDfuStatusTitle, colorViolet(), LV_PART_MAIN);
            lv_label_set_text(mDfuStatusDetail, "Checking USB-C & pump");
            lv_obj_set_hidden(mDfuRetryBtn, true);
        }
        else if (mState.updateModeActive && mState.updateModeRejected)
        {
            lv_label_set_text(mDfuStatusTitle, "USB Stop Failed");
            lv_obj_set_style_text_color(mDfuStatusTitle, colorRed(), LV_PART_MAIN);
            lv_label_set_text(mDfuStatusDetail, "DFU may still be active");
            lv_obj_set_hidden(mDfuRetryBtn, true);
        }
        else if (mState.updateModeActive)
        {
            lv_label_set_text(mDfuStatusTitle, "USB Update Ready");
            lv_obj_set_style_text_color(mDfuStatusTitle, colorGreen(), LV_PART_MAIN);
            lv_label_set_text(mDfuStatusDetail, "Flash firmware via USB-C");
            lv_obj_set_hidden(mDfuRetryBtn, true);
        }
        else if (mState.updateModeRejected)
        {
            lv_label_set_text(mDfuStatusTitle, "Update Rejected");
            lv_obj_set_style_text_color(mDfuStatusTitle, colorRed(), LV_PART_MAIN);
            lv_label_set_text(mDfuStatusDetail, "Connect USB-C & stop delivery");
            lv_obj_set_hidden(mDfuRetryBtn, false);
        }
        else
        {
            lv_label_set_text(mDfuStatusTitle, "USB Update Ended");
            lv_obj_set_style_text_color(mDfuStatusTitle, colorAmber(), LV_PART_MAIN);
            lv_label_set_text(mDfuStatusDetail, "Transport disabled");
            lv_obj_set_hidden(mDfuRetryBtn, false);
        }
    }

    void SettingsScreen::buildDisplayTimeoutView()
    {
        createSettingsHeader(mRoot, this, "Screen Timeout", [](lv_event_t *e) {
            auto *self = static_cast<SettingsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->mViewMode = ViewMode::MENU;
                self->rebuildView();
            }
        });

        lv_obj_t *list = createScrollList(mRoot);
        static constexpr uint16_t PRESETS[4] = {15U, 30U, 60U, 120U};
        lv_obj_t *focusBtn = nullptr;

        for (uint16_t sec : PRESETS)
        {
            char labelBuf[16];
            snprintf(labelBuf, sizeof(labelBuf), "%u sec", static_cast<unsigned>(sec));
            const bool active = (mState.displayTimeoutSec == sec);
            lv_obj_t *btn = addSettingsRow(list, this, labelBuf, active ? "Active" : "", [](lv_event_t *e) {
                auto *self = static_cast<SettingsScreen *>(lv_event_get_user_data(e));
                auto *target = static_cast<lv_obj_t *>(lv_event_get_target(e));
                if (self == nullptr || target == nullptr)
                {
                    return;
                }
                const auto chosenSec = static_cast<uint16_t>(reinterpret_cast<uintptr_t>(lv_obj_get_user_data(target)));
                self->mState.displayTimeoutSec = chosenSec;
                if (self->mCallbacks.onSetDisplayTimeout != nullptr)
                {
                    self->mCallbacks.onSetDisplayTimeout(self->mCallbacks.userData, chosenSec);
                }
                self->mViewMode = ViewMode::MENU;
                self->rebuildView();
            });
            lv_obj_set_user_data(btn, reinterpret_cast<void *>(static_cast<uintptr_t>(sec)));
            if (active || focusBtn == nullptr)
            {
                focusBtn = btn;
            }
        }

        if (!mPreserveModalFocus && focusBtn != nullptr)
        {
            lv_group_focus_obj(focusBtn);
        }
    }
} // namespace hmi_ui
