#include "TbrScreen.h"
#include "UiTheme.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace hmi_ui
{
    namespace
    {
        void styleRateSpinbox(lv_obj_t *spinbox)
        {
            lv_obj_set_style_bg_color(spinbox, colorSurface(), LV_PART_MAIN);
            lv_obj_set_style_bg_opa(spinbox, LV_OPA_COVER, LV_PART_MAIN);
            lv_obj_set_style_border_width(spinbox, 2, LV_PART_MAIN);
            lv_obj_set_style_border_color(spinbox, colorDivider(), LV_PART_MAIN);
            lv_obj_set_style_border_color(spinbox, colorViolet(), LV_PART_MAIN | LV_STATE_FOCUSED);
            lv_obj_set_style_border_color(spinbox, colorCyan(), LV_PART_MAIN | LV_STATE_EDITED);
            lv_obj_set_style_radius(spinbox, 4, LV_PART_MAIN);
            lv_obj_set_style_pad_ver(spinbox, 3, LV_PART_MAIN);
            lv_obj_set_style_pad_hor(spinbox, 6, LV_PART_MAIN);
            lv_obj_set_style_text_font(spinbox, fontLg(), LV_PART_MAIN);
            lv_obj_set_style_text_color(spinbox, colorTextPrimary(), LV_PART_MAIN);
            lv_obj_set_style_bg_color(spinbox, colorViolet(), LV_PART_CURSOR);
            lv_obj_set_style_bg_opa(spinbox, LV_OPA_COVER, LV_PART_CURSOR);
            lv_obj_set_style_text_color(spinbox, colorBg(), LV_PART_CURSOR);
        }

        void styleCompactRoller(lv_obj_t *roller)
        {
            lv_obj_set_style_bg_color(roller, colorSurface(), LV_PART_MAIN);
            lv_obj_set_style_bg_opa(roller, LV_OPA_COVER, LV_PART_MAIN);
            lv_obj_set_style_border_width(roller, 2, LV_PART_MAIN);
            lv_obj_set_style_border_color(roller, colorDivider(), LV_PART_MAIN);
            lv_obj_set_style_border_color(roller, colorViolet(), LV_PART_MAIN | LV_STATE_FOCUSED);
            lv_obj_set_style_border_color(roller, colorCyan(), LV_PART_MAIN | LV_STATE_EDITED);
            lv_obj_set_style_radius(roller, 4, LV_PART_MAIN);
            lv_obj_set_style_text_font(roller, fontSm(), LV_PART_MAIN);
            lv_obj_set_style_text_color(roller, colorTextPrimary(), LV_PART_MAIN);
            lv_obj_set_style_bg_opa(roller, LV_OPA_TRANSP, LV_PART_SELECTED);
            lv_obj_set_style_text_color(roller, colorTextPrimary(), LV_PART_SELECTED);
            lv_obj_set_style_text_color(roller, colorCyan(), LV_PART_SELECTED | LV_STATE_EDITED);
        }

        uint16_t computeRemainingMinutes(const TempBasalRate &tbr, time_t now)
        {
            if (!tbr.active || now <= 0 || tbr.endTimestamp <= now)
            {
                return 0U;
            }
            const int64_t remSec = static_cast<int64_t>(tbr.endTimestamp - now);
            const int64_t remMin = (remSec + 59) / 60;
            return static_cast<uint16_t>(std::min<int64_t>(remMin, TempBasalRate::MAX_DURATION_MINUTES));
        }
    } // namespace

    int32_t TbrScreen::resolveMaxRateCentiUph(const HmiState &state)
    {
        float maxRate = DEFAULT_MAX_BASAL_RATE_UPH;
        if (state.hasPumpState && std::isfinite(state.pump.safetyLimits.maxBasalRateUph) &&
            state.pump.safetyLimits.maxBasalRateUph > 0.0f)
        {
            maxRate = std::min(state.pump.safetyLimits.maxBasalRateUph, SafetyLimits::HARD_MAX_BASAL_RATE_UPH);
        }
        const int32_t centi = static_cast<int32_t>(std::floor((maxRate * 100.0f) + 0.5f));
        return std::max<int32_t>(1, centi);
    }

    const char *TbrScreen::durationRollerOptions()
    {
        static char sOptions[768] = {};
        if (sOptions[0] == '\0')
        {
            size_t offset = 0U;
            constexpr uint16_t COUNT = MAX_DURATION_MIN / DURATION_STEP_MIN;
            for (uint16_t i = 1U; i <= COUNT; ++i)
            {
                const uint16_t mins = static_cast<uint16_t>(i * DURATION_STEP_MIN);
                char item[12];
                formatDuration(mins, item, sizeof(item));
                const int written =
                    snprintf(sOptions + offset, sizeof(sOptions) - offset, "%s%s", item, (i < COUNT) ? "\n" : "");
                if (written <= 0 || static_cast<size_t>(written) >= (sizeof(sOptions) - offset))
                {
                    break;
                }
                offset += static_cast<size_t>(written);
            }
        }
        return sOptions;
    }

    void TbrScreen::formatDuration(uint16_t minutes, char *buf, size_t size)
    {
        if (buf == nullptr || size == 0U)
        {
            return;
        }
        const unsigned h = static_cast<unsigned>(minutes / 60U);
        const unsigned m = static_cast<unsigned>(minutes % 60U);
        if (h == 0U)
        {
            snprintf(buf, size, "%um", m);
        }
        else
        {
            snprintf(buf, size, "%uh %02um", h, m);
        }
    }

    void TbrScreen::create(lv_obj_t *parent, const HmiState &state, time_t now, const TbrScreenCallbacks &callbacks)
    {
        reset();
        if (parent == nullptr)
        {
            return;
        }

        mParent = parent;
        mState = state;
        mNow = now;
        mCallbacks = callbacks;
        mMaxRateCentiUph = resolveMaxRateCentiUph(state);
        mDraftDurationMin = DEFAULT_DURATION_MIN;

        const bool active = state.hasPumpState && state.pump.activeTbr.active;
        const float initialRate = active ? state.pump.activeTbr.rateUph : state.pump.scheduledBasalRateUph;
        mDraftRateCentiUph =
            std::clamp(static_cast<int32_t>(std::floor((initialRate * 100.0f) + 0.5f)), 0, mMaxRateCentiUph);
        mReplacingActive = active;
        mViewMode = active ? ViewMode::ACTIVE : ViewMode::EDIT;

        rebuildView();
    }

    void TbrScreen::updateState(const HmiState &state, time_t now, bool preserveModalFocus)
    {
        if (!isCreated())
        {
            return;
        }
        mState = state;
        mNow = now;
        mMaxRateCentiUph = resolveMaxRateCentiUph(state);
        if (mViewMode == ViewMode::ACTIVE)
        {
            if (mState.hasPumpState && mState.pump.activeTbr.active)
            {
                updateActiveLabels();
                return;
            }
            mReplacingActive = false;
            mPreserveModalFocus = preserveModalFocus;
            mViewMode = ViewMode::EDIT;
            rebuildView();
            mPreserveModalFocus = false;
        }
    }

    void TbrScreen::reset()
    {
        mParent = nullptr;
        mRoot = nullptr;
        mActiveRateLabel = nullptr;
        mActiveRemLabel = nullptr;
        mRateSpinbox = nullptr;
        mDurationRoller = nullptr;
        mFooterLabel = nullptr;
        mPrimaryBtn = nullptr;
        mSecondaryBtn = nullptr;
        mPreserveModalFocus = false;
    }

    void TbrScreen::rebuildView()
    {
        if (mParent == nullptr)
        {
            return;
        }

        mActiveRateLabel = nullptr;
        mActiveRemLabel = nullptr;
        mRateSpinbox = nullptr;
        mDurationRoller = nullptr;
        mFooterLabel = nullptr;
        mPrimaryBtn = nullptr;
        mSecondaryBtn = nullptr;

        if (mRoot == nullptr)
        {
            mRoot = lv_obj_create(mParent);
            lv_obj_remove_style_all(mRoot);
            lv_obj_set_size(mRoot, DISPLAY_WIDTH, DISPLAY_HEIGHT);
            lv_obj_set_pos(mRoot, 0, 0);
            lv_obj_set_style_bg_color(mRoot, colorBg(), LV_PART_MAIN);
            lv_obj_set_style_bg_opa(mRoot, LV_OPA_COVER, LV_PART_MAIN);
            lv_obj_set_scrollable(mRoot, false);

            lv_obj_add_event_cb(
                mRoot,
                [](lv_event_t *e) {
                    auto *self = static_cast<TbrScreen *>(lv_event_get_user_data(e));
                    if (self != nullptr && self->mRoot == lv_event_get_target(e))
                    {
                        self->reset();
                    }
                },
                LV_EVENT_DELETE, this);
        }
        else
        {
            // Keep mRoot at its original z-order so view transitions never rise above an open modal overlay.
            lv_obj_clean(mRoot);
        }

        switch (mViewMode)
        {
        case ViewMode::ACTIVE:
            buildActiveView();
            break;
        case ViewMode::EDIT:
            buildEditView();
            break;
        case ViewMode::CONFIRM_START:
            buildConfirmStartView();
            break;
        case ViewMode::CONFIRM_CANCEL:
            buildConfirmCancelView();
            break;
        }
    }

    void TbrScreen::buildActiveView()
    {
        lv_obj_t *backBtn = lv_button_create(mRoot);
        styleFlatMenuButton(backBtn);
        lv_obj_set_size(backBtn, 24, 18);
        lv_obj_set_pos(backBtn, 4, 3);
        lv_obj_t *backLbl = lv_label_create(backBtn);
        lv_label_set_text(backLbl, LV_SYMBOL_LEFT);
        lv_obj_center(backLbl);
        lv_obj_add_event_cb(
            backBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<TbrScreen *>(lv_event_get_user_data(e));
                if (self != nullptr && self->mCallbacks.onClose != nullptr)
                {
                    self->mCallbacks.onClose(self->mCallbacks.userData);
                }
            },
            LV_EVENT_CLICKED, this);

        lv_obj_t *title = lv_label_create(mRoot);
        lv_label_set_text(title, "TEMP BASAL ACTIVE");
        lv_obj_set_style_text_font(title, fontXs(), LV_PART_MAIN);
        lv_obj_set_style_text_color(title, colorViolet(), LV_PART_MAIN);
        lv_obj_set_pos(title, 34, 5);

        mActiveRateLabel = lv_label_create(mRoot);
        lv_obj_set_style_text_font(mActiveRateLabel, fontLg(), LV_PART_MAIN);
        lv_obj_set_style_text_color(mActiveRateLabel, colorViolet(), LV_PART_MAIN);
        lv_obj_set_pos(mActiveRateLabel, 8, 25);

        mActiveRemLabel = lv_label_create(mRoot);
        lv_obj_set_style_text_font(mActiveRemLabel, fontSm(), LV_PART_MAIN);
        lv_obj_set_style_text_color(mActiveRemLabel, colorTextPrimary(), LV_PART_MAIN);
        lv_obj_set_pos(mActiveRemLabel, 108, 30);

        mFooterLabel = lv_label_create(mRoot);
        lv_obj_set_style_text_font(mFooterLabel, fontXs(), LV_PART_MAIN);
        lv_obj_set_style_text_color(mFooterLabel, colorTextMuted(), LV_PART_MAIN);
        lv_obj_set_pos(mFooterLabel, 8, 55);

        updateActiveLabels();

        mPrimaryBtn = lv_button_create(mRoot);
        styleActionButton(mPrimaryBtn, true);
        lv_obj_set_size(mPrimaryBtn, 78, 28);
        lv_obj_set_pos(mPrimaryBtn, 200, 6);
        lv_label_set_text(lv_label_create(mPrimaryBtn), "Cancel");
        lv_obj_center(lv_obj_get_child(mPrimaryBtn, 0));
        lv_obj_add_event_cb(
            mPrimaryBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<TbrScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->mViewMode = ViewMode::CONFIRM_CANCEL;
                    self->rebuildView();
                }
            },
            LV_EVENT_CLICKED, this);

        mSecondaryBtn = lv_button_create(mRoot);
        styleActionButton(mSecondaryBtn, false);
        lv_obj_set_size(mSecondaryBtn, 78, 28);
        lv_obj_set_pos(mSecondaryBtn, 200, 42);
        lv_label_set_text(lv_label_create(mSecondaryBtn), "Replace");
        lv_obj_center(lv_obj_get_child(mSecondaryBtn, 0));
        lv_obj_add_event_cb(
            mSecondaryBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<TbrScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->mReplacingActive = true;
                    self->mViewMode = ViewMode::EDIT;
                    self->rebuildView();
                }
            },
            LV_EVENT_CLICKED, this);

        lv_group_focus_obj(mPrimaryBtn);
        lv_group_set_editing(lv_group_get_default(), false);
    }

    void TbrScreen::updateActiveLabels()
    {
        if (mActiveRateLabel != nullptr)
        {
            char rateBuf[20];
            snprintf(rateBuf, sizeof(rateBuf), "%.2f U/h", static_cast<double>(mState.pump.activeTbr.rateUph));
            lv_label_set_text(mActiveRateLabel, rateBuf);
        }
        if (mActiveRemLabel != nullptr)
        {
            char remBuf[24];
            const uint16_t remMin = computeRemainingMinutes(mState.pump.activeTbr, mNow);
            if (remMin > 0U)
            {
                char durBuf[12];
                formatDuration(remMin, durBuf, sizeof(durBuf));
                snprintf(remBuf, sizeof(remBuf), "%s left", durBuf);
            }
            else
            {
                snprintf(remBuf, sizeof(remBuf), "Active");
            }
            lv_label_set_text(mActiveRemLabel, remBuf);
        }
        if (mFooterLabel != nullptr)
        {
            char schedBuf[28];
            snprintf(schedBuf, sizeof(schedBuf), "Sched: %.2f U/h",
                     static_cast<double>(mState.pump.scheduledBasalRateUph));
            lv_label_set_text(mFooterLabel, schedBuf);
        }
    }

    void TbrScreen::buildEditView()
    {
        lv_obj_t *title = lv_label_create(mRoot);
        lv_label_set_text(title, mReplacingActive ? "REPLACE TBR" : "TEMP BASAL");
        lv_obj_set_style_text_font(title, fontXs(), LV_PART_MAIN);
        lv_obj_set_style_text_color(title, colorViolet(), LV_PART_MAIN);
        lv_obj_set_pos(title, 8, 4);

        mRateSpinbox = lv_spinbox_create(mRoot);
        lv_spinbox_set_range(mRateSpinbox, 0, mMaxRateCentiUph);
        lv_spinbox_set_rollover(mRateSpinbox, false);
        lv_spinbox_set_digit_format(mRateSpinbox, 4, 2);
        lv_spinbox_set_cursor_pos(mRateSpinbox, 2);
        lv_spinbox_set_value(mRateSpinbox, mDraftRateCentiUph);
        lv_obj_set_size(mRateSpinbox, 86, 32);
        lv_obj_set_pos(mRateSpinbox, 8, 20);
        styleRateSpinbox(mRateSpinbox);
        lv_obj_add_event_cb(
            mRateSpinbox,
            [](lv_event_t *e) {
                auto *self = static_cast<TbrScreen *>(lv_event_get_user_data(e));
                if (self != nullptr && self->mRateSpinbox != nullptr)
                {
                    self->mDraftRateCentiUph = lv_spinbox_get_value(self->mRateSpinbox);
                    self->updateEditFooter();
                }
            },
            LV_EVENT_VALUE_CHANGED, this);

        lv_obj_t *unitLbl = lv_label_create(mRoot);
        lv_label_set_text(unitLbl, "U/h");
        lv_obj_set_style_text_font(unitLbl, fontXs(), LV_PART_MAIN);
        lv_obj_set_style_text_color(unitLbl, colorViolet(), LV_PART_MAIN);
        lv_obj_set_pos(unitLbl, 97, 29);

        mDurationRoller = lv_roller_create(mRoot);
        lv_roller_set_options(mDurationRoller, durationRollerOptions(), LV_ROLLER_MODE_NORMAL);
        lv_roller_set_visible_row_count(mDurationRoller, 1);
        const uint32_t selIdx = static_cast<uint32_t>((mDraftDurationMin / DURATION_STEP_MIN) - 1U);
        lv_roller_set_selected(mDurationRoller, selIdx, LV_ANIM_OFF);
        lv_obj_set_size(mDurationRoller, 76, 32);
        lv_obj_set_pos(mDurationRoller, 124, 20);
        styleCompactRoller(mDurationRoller);
        lv_obj_add_event_cb(
            mDurationRoller,
            [](lv_event_t *e) {
                auto *self = static_cast<TbrScreen *>(lv_event_get_user_data(e));
                if (self != nullptr && self->mDurationRoller != nullptr)
                {
                    const uint32_t idx = lv_roller_get_selected(self->mDurationRoller);
                    self->mDraftDurationMin = static_cast<uint16_t>((idx + 1U) * DURATION_STEP_MIN);
                }
            },
            LV_EVENT_VALUE_CHANGED, this);

        mFooterLabel = lv_label_create(mRoot);
        lv_obj_set_style_text_font(mFooterLabel, fontXs(), LV_PART_MAIN);
        lv_obj_set_pos(mFooterLabel, 8, 57);
        updateEditFooter();

        mPrimaryBtn = lv_button_create(mRoot);
        styleActionButton(mPrimaryBtn, false);
        lv_obj_set_size(mPrimaryBtn, 68, 28);
        lv_obj_set_pos(mPrimaryBtn, 208, 6);
        lv_label_set_text(lv_label_create(mPrimaryBtn), "Next");
        lv_obj_center(lv_obj_get_child(mPrimaryBtn, 0));
        lv_obj_add_event_cb(
            mPrimaryBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<TbrScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->mViewMode = ViewMode::CONFIRM_START;
                    self->rebuildView();
                }
            },
            LV_EVENT_CLICKED, this);

        mSecondaryBtn = lv_button_create(mRoot);
        styleActionButton(mSecondaryBtn, false);
        lv_obj_set_size(mSecondaryBtn, 68, 28);
        lv_obj_set_pos(mSecondaryBtn, 208, 42);
        lv_label_set_text(lv_label_create(mSecondaryBtn), "Cancel");
        lv_obj_center(lv_obj_get_child(mSecondaryBtn, 0));
        lv_obj_add_event_cb(
            mSecondaryBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<TbrScreen *>(lv_event_get_user_data(e));
                if (self == nullptr)
                {
                    return;
                }
                if (self->mReplacingActive && self->mState.hasPumpState && self->mState.pump.activeTbr.active)
                {
                    self->mViewMode = ViewMode::ACTIVE;
                    self->rebuildView();
                }
                else if (self->mCallbacks.onClose != nullptr)
                {
                    self->mCallbacks.onClose(self->mCallbacks.userData);
                }
            },
            LV_EVENT_CLICKED, this);

        lv_group_focus_obj(mRateSpinbox);
        if (!mPreserveModalFocus)
        {
            lv_group_set_editing(lv_group_get_default(), true);
        }
    }

    void TbrScreen::buildConfirmStartView()
    {
        lv_obj_t *title = lv_label_create(mRoot);
        lv_label_set_text(title, mReplacingActive ? "Replace Temp Basal?" : "Start Temp Basal?");
        lv_obj_set_style_text_font(title, fontSm(), LV_PART_MAIN);
        lv_obj_set_style_text_color(title, colorViolet(), LV_PART_MAIN);
        lv_obj_set_pos(title, 8, 6);

        char durBuf[12];
        formatDuration(mDraftDurationMin, durBuf, sizeof(durBuf));
        char summaryBuf[36];
        snprintf(summaryBuf, sizeof(summaryBuf), "%.2f U/h for %s", static_cast<double>(selectedRateUph()), durBuf);
        lv_obj_t *summary = lv_label_create(mRoot);
        lv_label_set_text(summary, summaryBuf);
        lv_obj_set_style_text_font(summary, fontMd(), LV_PART_MAIN);
        lv_obj_set_style_text_color(summary, colorTextPrimary(), LV_PART_MAIN);
        lv_obj_set_pos(summary, 8, 28);

        lv_obj_t *hint = lv_label_create(mRoot);
        lv_label_set_text(hint, "Click Start to confirm");
        lv_obj_set_style_text_font(hint, fontXs(), LV_PART_MAIN);
        lv_obj_set_style_text_color(hint, colorTextMuted(), LV_PART_MAIN);
        lv_obj_set_pos(hint, 8, 54);

        mPrimaryBtn = lv_button_create(mRoot);
        styleActionButton(mPrimaryBtn, false);
        lv_obj_set_size(mPrimaryBtn, 72, 28);
        lv_obj_set_pos(mPrimaryBtn, 204, 6);
        lv_label_set_text(lv_label_create(mPrimaryBtn), "Start");
        lv_obj_center(lv_obj_get_child(mPrimaryBtn, 0));
        lv_obj_add_event_cb(
            mPrimaryBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<TbrScreen *>(lv_event_get_user_data(e));
                if (self != nullptr && self->mCallbacks.onStartTbr != nullptr)
                {
                    self->mCallbacks.onStartTbr(self->mCallbacks.userData, self->selectedRateUph(),
                                                self->mDraftDurationMin);
                }
            },
            LV_EVENT_CLICKED, this);

        mSecondaryBtn = lv_button_create(mRoot);
        styleActionButton(mSecondaryBtn, false);
        lv_obj_set_size(mSecondaryBtn, 72, 28);
        lv_obj_set_pos(mSecondaryBtn, 204, 42);
        lv_label_set_text(lv_label_create(mSecondaryBtn), "Back");
        lv_obj_center(lv_obj_get_child(mSecondaryBtn, 0));
        lv_obj_add_event_cb(
            mSecondaryBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<TbrScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->mViewMode = ViewMode::EDIT;
                    self->rebuildView();
                }
            },
            LV_EVENT_CLICKED, this);

        lv_group_focus_obj(mPrimaryBtn);
        lv_group_set_editing(lv_group_get_default(), false);
    }

    void TbrScreen::buildConfirmCancelView()
    {
        lv_obj_t *title = lv_label_create(mRoot);
        lv_label_set_text(title, "Cancel Temp Basal?");
        lv_obj_set_style_text_font(title, fontSm(), LV_PART_MAIN);
        lv_obj_set_style_text_color(title, colorAmber(), LV_PART_MAIN);
        lv_obj_set_pos(title, 8, 6);

        char summaryBuf[32];
        snprintf(summaryBuf, sizeof(summaryBuf), "Resume %.2f U/h",
                 static_cast<double>(mState.pump.scheduledBasalRateUph));
        lv_obj_t *summary = lv_label_create(mRoot);
        lv_label_set_text(summary, summaryBuf);
        lv_obj_set_style_text_font(summary, fontMd(), LV_PART_MAIN);
        lv_obj_set_style_text_color(summary, colorTextPrimary(), LV_PART_MAIN);
        lv_obj_set_pos(summary, 8, 28);

        char detailBuf[28];
        snprintf(detailBuf, sizeof(detailBuf), "Active: %.2f U/h", static_cast<double>(mState.pump.activeTbr.rateUph));
        lv_obj_t *detail = lv_label_create(mRoot);
        lv_label_set_text(detail, detailBuf);
        lv_obj_set_style_text_font(detail, fontXs(), LV_PART_MAIN);
        lv_obj_set_style_text_color(detail, colorTextMuted(), LV_PART_MAIN);
        lv_obj_set_pos(detail, 8, 54);

        mPrimaryBtn = lv_button_create(mRoot);
        styleActionButton(mPrimaryBtn, true);
        lv_obj_set_size(mPrimaryBtn, 76, 28);
        lv_obj_set_pos(mPrimaryBtn, 200, 6);
        lv_label_set_text(lv_label_create(mPrimaryBtn), "Stop TBR");
        lv_obj_center(lv_obj_get_child(mPrimaryBtn, 0));
        lv_obj_add_event_cb(
            mPrimaryBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<TbrScreen *>(lv_event_get_user_data(e));
                if (self != nullptr && self->mCallbacks.onCancelTbr != nullptr)
                {
                    self->mCallbacks.onCancelTbr(self->mCallbacks.userData);
                }
            },
            LV_EVENT_CLICKED, this);

        mSecondaryBtn = lv_button_create(mRoot);
        styleActionButton(mSecondaryBtn, false);
        lv_obj_set_size(mSecondaryBtn, 76, 28);
        lv_obj_set_pos(mSecondaryBtn, 200, 42);
        lv_label_set_text(lv_label_create(mSecondaryBtn), "Keep");
        lv_obj_center(lv_obj_get_child(mSecondaryBtn, 0));
        lv_obj_add_event_cb(
            mSecondaryBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<TbrScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->mViewMode = ViewMode::ACTIVE;
                    self->rebuildView();
                }
            },
            LV_EVENT_CLICKED, this);

        lv_group_focus_obj(mPrimaryBtn);
        lv_group_set_editing(lv_group_get_default(), false);
    }

    void TbrScreen::updateEditFooter()
    {
        if (mFooterLabel == nullptr)
        {
            return;
        }
        const float rate = selectedRateUph();
        const float maxR = maxRateUph();
        char buf[32];
        if (rate >= (maxR * 0.8f))
        {
            snprintf(buf, sizeof(buf), "Max basal: %.2f U/h", static_cast<double>(maxR));
            lv_obj_set_style_text_color(mFooterLabel, colorAmber(), LV_PART_MAIN);
        }
        else
        {
            snprintf(buf, sizeof(buf), "Sched: %.2f U/h", static_cast<double>(mState.pump.scheduledBasalRateUph));
            lv_obj_set_style_text_color(mFooterLabel, colorTextMuted(), LV_PART_MAIN);
        }
        lv_label_set_text(mFooterLabel, buf);
    }

    float TbrScreen::selectedRateUph() const
    {
        if (mRateSpinbox != nullptr)
        {
            return static_cast<float>(lv_spinbox_get_value(mRateSpinbox)) / 100.0f;
        }
        return static_cast<float>(mDraftRateCentiUph) / 100.0f;
    }

    void TbrScreen::setSelectedRateUph(float rateUph)
    {
        const int32_t centi =
            std::clamp(static_cast<int32_t>(std::floor((rateUph * 100.0f) + 0.5f)), 0, mMaxRateCentiUph);
        mDraftRateCentiUph = centi;
        if (mRateSpinbox != nullptr)
        {
            lv_spinbox_set_value(mRateSpinbox, centi);
            updateEditFooter();
        }
    }

    uint16_t TbrScreen::selectedDurationMinutes() const
    {
        if (mDurationRoller != nullptr)
        {
            return static_cast<uint16_t>((lv_roller_get_selected(mDurationRoller) + 1U) * DURATION_STEP_MIN);
        }
        return mDraftDurationMin;
    }

    void TbrScreen::setSelectedDurationMinutes(uint16_t minutes)
    {
        uint16_t clamped = std::clamp<uint16_t>(minutes, MIN_DURATION_MIN, MAX_DURATION_MIN);
        clamped = static_cast<uint16_t>(((clamped + (DURATION_STEP_MIN / 2U)) / DURATION_STEP_MIN) * DURATION_STEP_MIN);
        clamped = std::clamp<uint16_t>(clamped, MIN_DURATION_MIN, MAX_DURATION_MIN);
        mDraftDurationMin = clamped;
        if (mDurationRoller != nullptr)
        {
            lv_roller_set_selected(mDurationRoller, static_cast<uint32_t>((clamped / DURATION_STEP_MIN) - 1U),
                                   LV_ANIM_OFF);
        }
    }
} // namespace hmi_ui
