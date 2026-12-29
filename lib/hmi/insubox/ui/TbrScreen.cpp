#include "TbrScreen.h"
#include "SettingsWidgets.h"
#include "TimeText.h"
#include "UiTheme.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace hmi_ui
{
    void TbrScreen::applyState(const HmiState &state)
    {
        mState.hasPumpState = state.hasPumpState;
        mState.activeTbr = state.pump.activeTbr;
        mState.scheduledBasalRateUph = state.pump.scheduledBasalRateUph;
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
        formatDurationMinutes(minutes, buf, size, true);
    }

    void TbrScreen::create(lv_obj_t *parent, const HmiState &state, time_t now, const TbrScreenCallbacks &callbacks)
    {
        reset();
        if (parent == nullptr)
        {
            return;
        }

        mParent = parent;
        applyState(state);
        mNow = now;
        mCallbacks = callbacks;
        mMaxRateCentiUph = resolveMaxBasalRateCentiUph(state);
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
        applyState(state);
        mNow = now;
        mMaxRateCentiUph = resolveMaxBasalRateCentiUph(state);
        if (mViewMode == ViewMode::ACTIVE)
        {
            if (mState.hasPumpState && mState.activeTbr.active)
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
        createSettingsHeader(mRoot, this, "Temp Basal Active", [](lv_event_t *e) {
            auto *self = static_cast<TbrScreen *>(lv_event_get_user_data(e));
            if (self != nullptr && self->mCallbacks.onClose != nullptr)
            {
                self->mCallbacks.onClose(self->mCallbacks.userData);
            }
        });

        mActiveRateLabel = lv_label_create(mRoot);
        lv_obj_set_style_text_font(mActiveRateLabel, fontXl(), LV_PART_MAIN);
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

        mPrimaryBtn = createActionBtn(
            mRoot, "Cancel", true, ACTION_COL_X, 22, ACTION_BTN_WIDTH, ACTION_BTN_HEIGHT,
            [](lv_event_t *e) {
                auto *self = static_cast<TbrScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->mViewMode = ViewMode::CONFIRM_CANCEL;
                    self->rebuildView();
                }
            },
            this);

        mSecondaryBtn = createActionBtn(
            mRoot, "Replace", false, ACTION_COL_X, 49, ACTION_BTN_WIDTH, ACTION_BTN_HEIGHT,
            [](lv_event_t *e) {
                auto *self = static_cast<TbrScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->mReplacingActive = true;
                    self->mViewMode = ViewMode::EDIT;
                    self->rebuildView();
                }
            },
            this);

        lv_group_focus_obj(mPrimaryBtn);
        lv_group_set_editing(lv_group_get_default(), false);
    }

    void TbrScreen::updateActiveLabels()
    {
        if (mActiveRateLabel != nullptr)
        {
            char rateBuf[20];
            snprintf(rateBuf, sizeof(rateBuf), "%.2f U/h", static_cast<double>(mState.activeTbr.rateUph));
            lv_label_set_text(mActiveRateLabel, rateBuf);
        }
        if (mActiveRemLabel != nullptr)
        {
            char remBuf[24];
            const uint16_t remMin =
                mState.activeTbr.active
                    ? computeRemainingMinutes(mNow, mState.activeTbr.endTimestamp, TempBasalRate::MAX_DURATION_MINUTES)
                    : 0U;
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
            snprintf(schedBuf, sizeof(schedBuf), "Sched: %.2f U/h", static_cast<double>(mState.scheduledBasalRateUph));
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
        lv_obj_set_size(mRateSpinbox, 100, 34);
        lv_obj_set_pos(mRateSpinbox, 8, 20);
        styleStandardSpinbox(mRateSpinbox, fontXl());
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
        lv_obj_set_pos(unitLbl, 111, 30);

        mDurationRoller = lv_roller_create(mRoot);
        lv_roller_set_options(mDurationRoller, durationRollerOptions(), LV_ROLLER_MODE_NORMAL);
        lv_roller_set_visible_row_count(mDurationRoller, 1);
        const uint32_t selIdx = static_cast<uint32_t>((mDraftDurationMin / DURATION_STEP_MIN) - 1U);
        lv_roller_set_selected(mDurationRoller, selIdx, LV_ANIM_OFF);
        lv_obj_set_size(mDurationRoller, 68, 34);
        lv_obj_set_pos(mDurationRoller, 136, 20);
        styleStandardRoller(mDurationRoller);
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

        mPrimaryBtn = createActionBtn(
            mRoot, "Next", false, ACTION_COL_X, ACTION_TOP_Y, ACTION_BTN_WIDTH, ACTION_BTN_HEIGHT,
            [](lv_event_t *e) {
                auto *self = static_cast<TbrScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->mViewMode = ViewMode::CONFIRM_START;
                    self->rebuildView();
                }
            },
            this);

        mSecondaryBtn = createActionBtn(
            mRoot, "Cancel", false, ACTION_COL_X, ACTION_BOT_Y, ACTION_BTN_WIDTH, ACTION_BTN_HEIGHT,
            [](lv_event_t *e) {
                auto *self = static_cast<TbrScreen *>(lv_event_get_user_data(e));
                if (self == nullptr)
                {
                    return;
                }
                if (self->mReplacingActive && self->mState.hasPumpState && self->mState.activeTbr.active)
                {
                    self->mViewMode = ViewMode::ACTIVE;
                    self->rebuildView();
                }
                else if (self->mCallbacks.onClose != nullptr)
                {
                    self->mCallbacks.onClose(self->mCallbacks.userData);
                }
            },
            this);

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
        lv_obj_set_style_text_font(summary, fontSm(), LV_PART_MAIN);
        lv_obj_set_style_text_color(summary, colorTextPrimary(), LV_PART_MAIN);
        lv_obj_set_pos(summary, 8, 28);

        lv_obj_t *hint = lv_label_create(mRoot);
        lv_label_set_text(hint, "Click Start to confirm");
        lv_obj_set_style_text_font(hint, fontXs(), LV_PART_MAIN);
        lv_obj_set_style_text_color(hint, colorTextMuted(), LV_PART_MAIN);
        lv_obj_set_pos(hint, 8, 54);

        mPrimaryBtn = createActionBtn(
            mRoot, "Start", false, ACTION_COL_X, ACTION_TOP_Y, ACTION_BTN_WIDTH, ACTION_BTN_HEIGHT,
            [](lv_event_t *e) {
                auto *self = static_cast<TbrScreen *>(lv_event_get_user_data(e));
                if (self != nullptr && self->mCallbacks.onStartTbr != nullptr)
                {
                    self->mCallbacks.onStartTbr(self->mCallbacks.userData, self->selectedRateUph(),
                                                self->mDraftDurationMin);
                }
            },
            this);

        mSecondaryBtn = createActionBtn(
            mRoot, "Back", false, ACTION_COL_X, ACTION_BOT_Y, ACTION_BTN_WIDTH, ACTION_BTN_HEIGHT,
            [](lv_event_t *e) {
                auto *self = static_cast<TbrScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->mViewMode = ViewMode::EDIT;
                    self->rebuildView();
                }
            },
            this);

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
        snprintf(summaryBuf, sizeof(summaryBuf), "Resume %.2f U/h", static_cast<double>(mState.scheduledBasalRateUph));
        lv_obj_t *summary = lv_label_create(mRoot);
        lv_label_set_text(summary, summaryBuf);
        lv_obj_set_style_text_font(summary, fontSm(), LV_PART_MAIN);
        lv_obj_set_style_text_color(summary, colorTextPrimary(), LV_PART_MAIN);
        lv_obj_set_pos(summary, 8, 28);

        char detailBuf[28];
        snprintf(detailBuf, sizeof(detailBuf), "Active: %.2f U/h", static_cast<double>(mState.activeTbr.rateUph));
        lv_obj_t *detail = lv_label_create(mRoot);
        lv_label_set_text(detail, detailBuf);
        lv_obj_set_style_text_font(detail, fontXs(), LV_PART_MAIN);
        lv_obj_set_style_text_color(detail, colorTextMuted(), LV_PART_MAIN);
        lv_obj_set_pos(detail, 8, 54);

        mPrimaryBtn = createActionBtn(
            mRoot, "Stop", true, ACTION_COL_X, ACTION_TOP_Y, ACTION_BTN_WIDTH, ACTION_BTN_HEIGHT,
            [](lv_event_t *e) {
                auto *self = static_cast<TbrScreen *>(lv_event_get_user_data(e));
                if (self != nullptr && self->mCallbacks.onCancelTbr != nullptr)
                {
                    self->mCallbacks.onCancelTbr(self->mCallbacks.userData);
                }
            },
            this);

        mSecondaryBtn = createActionBtn(
            mRoot, "Keep", false, ACTION_COL_X, ACTION_BOT_Y, ACTION_BTN_WIDTH, ACTION_BTN_HEIGHT,
            [](lv_event_t *e) {
                auto *self = static_cast<TbrScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->mViewMode = ViewMode::ACTIVE;
                    self->rebuildView();
                }
            },
            this);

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
            snprintf(buf, sizeof(buf), "Sched: %.2f U/h", static_cast<double>(mState.scheduledBasalRateUph));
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
