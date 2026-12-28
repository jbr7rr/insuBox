#include "SafetyLimitsScreen.h"
#include "SettingsWidgets.h"
#include "UiTheme.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace hmi_ui
{
    namespace
    {
        int32_t floatToDeci(float value)
        {
            return static_cast<int32_t>(std::lround(static_cast<double>(value) * 10.0));
        }
    } // namespace

    const char *SafetyLimitsScreen::patientTypeLabel(PatientType type)
    {
        switch (type)
        {
        case PatientType::CHILD:
            return "Child";
        case PatientType::ADULT:
            return "Adult";
        case PatientType::INSULIN_RESISTANT:
            return "Insulin Res.";
        default:
            return "Unknown";
        }
    }

    bool SafetyLimitsScreen::limitsEqual(const SafetyLimits &a, const SafetyLimits &b)
    {
        constexpr float EPS = 0.01f;
        return (a.patientType == b.patientType) && (std::fabs(a.maxSingleBolusUnits - b.maxSingleBolusUnits) <= EPS) &&
               (std::fabs(a.maxBasalRateUph - b.maxBasalRateUph) <= EPS) &&
               (std::fabs(a.maxHourlyDeliveryUnits - b.maxHourlyDeliveryUnits) <= EPS) &&
               (std::fabs(a.lowReservoirWarningUnits - b.lowReservoirWarningUnits) <= EPS);
    }

    void SafetyLimitsScreen::create(lv_obj_t *parent, const HmiState &state,
                                    const SafetyLimitsScreenCallbacks &callbacks)
    {
        mParent = parent;
        mCallbacks = callbacks;
        mPreserveModalFocus = false;
        mHasBaseline = state.hasTherapySnapshot && state.pump.safetyLimits.isValid();
        if (mHasBaseline)
        {
            mOriginal = state.pump.safetyLimits;
            mDraft = mOriginal;
        }
        mViewMode = ViewMode::OVERVIEW;
        rebuildView();
    }

    void SafetyLimitsScreen::onStateUpdated(const HmiState &state, bool preserveModalFocus)
    {
        mPreserveModalFocus = preserveModalFocus;
        if (mRoot == nullptr)
        {
            return;
        }
        const bool snapshotValid = state.hasTherapySnapshot && state.pump.safetyLimits.isValid();
        if (!snapshotValid)
        {
            if (mHasBaseline)
            {
                mHasBaseline = false;
                mViewMode = ViewMode::OVERVIEW;
                rebuildView();
            }
            return;
        }
        if (!mHasBaseline || !limitsEqual(mOriginal, state.pump.safetyLimits))
        {
            mHasBaseline = true;
            mOriginal = state.pump.safetyLimits;
            mDraft = mOriginal;
            mViewMode = ViewMode::OVERVIEW;
            rebuildView();
        }
    }

    void SafetyLimitsScreen::reset()
    {
        mParent = nullptr;
        mRoot = nullptr;
        mSpinbox = nullptr;
        mPrimaryBtn = nullptr;
        mHasBaseline = false;
    }

    bool SafetyLimitsScreen::isDirty() const
    {
        return mHasBaseline && !limitsEqual(mDraft, mOriginal);
    }

    void SafetyLimitsScreen::applyPatientType(PatientType newType)
    {
        if (!SafetyLimits::isValidPatientType(newType))
        {
            return;
        }
        mDraft.patientType = newType;
        const PatientTypeCeilings ceilings = SafetyLimits::ceilingsFor(newType);
        mDraft.maxSingleBolusUnits = std::min(mDraft.maxSingleBolusUnits, ceilings.maxSingleBolusUnits);
        mDraft.maxBasalRateUph = std::min(mDraft.maxBasalRateUph, ceilings.maxBasalRateUph);
        mDraft.maxHourlyDeliveryUnits = std::min(mDraft.maxHourlyDeliveryUnits, ceilings.maxHourlyDeliveryUnits);
    }

    void SafetyLimitsScreen::commitSpinboxValue()
    {
        if (mSpinbox == nullptr)
        {
            return;
        }
        const int32_t raw = lv_spinbox_get_value(mSpinbox);
        const PatientTypeCeilings ceilings = SafetyLimits::ceilingsFor(mDraft.patientType);
        switch (mEditingField)
        {
        case LimitField::MAX_BOLUS:
            mDraft.maxSingleBolusUnits =
                std::clamp(static_cast<float>(raw) / 10.0f, 0.5f, ceilings.maxSingleBolusUnits);
            break;
        case LimitField::MAX_BASAL:
            mDraft.maxBasalRateUph = std::clamp(static_cast<float>(raw) / 10.0f, 0.1f, ceilings.maxBasalRateUph);
            break;
        case LimitField::MAX_HOURLY:
            mDraft.maxHourlyDeliveryUnits =
                std::clamp(static_cast<float>(raw) / 10.0f, 0.5f, ceilings.maxHourlyDeliveryUnits);
            break;
        case LimitField::LOW_RESERVOIR:
            mDraft.lowReservoirWarningUnits =
                std::clamp(static_cast<float>(raw), 0.0f, SafetyLimits::HARD_MAX_LOW_RESERVOIR_WARNING_U);
            break;
        }
    }

    void SafetyLimitsScreen::rebuildView()
    {
        if (mParent == nullptr)
        {
            return;
        }
        if (mRoot == nullptr)
        {
            mRoot = createPageRoot(mParent);
        }
        else
        {
            lv_obj_clean(mRoot);
            lv_obj_set_flex_flow(mRoot, LV_FLEX_FLOW_COLUMN);
        }

        mSpinbox = nullptr;
        mPrimaryBtn = nullptr;

        if (!mPreserveModalFocus && lv_group_get_default() != nullptr)
        {
            lv_group_set_editing(lv_group_get_default(), false);
        }

        if (!mHasBaseline)
        {
            buildUnavailableView();
            return;
        }

        switch (mViewMode)
        {
        case ViewMode::OVERVIEW:
            buildOverview();
            break;
        case ViewMode::EDIT_PATIENT_TYPE:
            buildPatientTypeView();
            break;
        case ViewMode::EDIT_LIMIT:
            buildEditLimitView();
            break;
        case ViewMode::CONFIRM_SAVE:
            buildConfirmSaveView();
            break;
        }
    }

    void SafetyLimitsScreen::buildUnavailableView()
    {
        lv_obj_t *backBtn = createSettingsHeader(mRoot, this, "Safety Limits", [](lv_event_t *e) {
            auto *self = static_cast<SafetyLimitsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr && self->mCallbacks.onClose != nullptr)
            {
                self->mCallbacks.onClose(self->mCallbacks.userData);
            }
        });

        lv_obj_t *title = lv_label_create(mRoot);
        lv_label_set_text(title, "Limits Unavailable");
        lv_obj_set_style_text_font(title, fontSm(), LV_PART_MAIN);
        lv_obj_set_style_text_color(title, colorAmber(), LV_PART_MAIN);
        lv_obj_set_style_pad_hor(title, 6, LV_PART_MAIN);
        lv_obj_set_style_pad_top(title, 6, LV_PART_MAIN);

        lv_obj_t *detail = lv_label_create(mRoot);
        lv_label_set_text(detail, "Waiting for pump state...");
        lv_obj_set_style_text_font(detail, fontXs(), LV_PART_MAIN);
        lv_obj_set_style_text_color(detail, colorTextMuted(), LV_PART_MAIN);
        lv_obj_set_style_pad_hor(detail, 6, LV_PART_MAIN);

        mPrimaryBtn = backBtn;
        if (!mPreserveModalFocus && backBtn != nullptr)
        {
            lv_group_focus_obj(backBtn);
        }
    }

    void SafetyLimitsScreen::buildOverview()
    {
        lv_obj_t *counter = nullptr;
        createSettingsHeader(
            mRoot, this, "Safety Limits",
            [](lv_event_t *e) {
                auto *self = static_cast<SafetyLimitsScreen *>(lv_event_get_user_data(e));
                if (self != nullptr && self->mCallbacks.onClose != nullptr)
                {
                    self->mCallbacks.onClose(self->mCallbacks.userData);
                }
            },
            nullptr, &counter);

        lv_obj_t *list = createScrollList(mRoot, counter);

        lv_obj_t *profileRow =
            addSettingsRow(list, this, "Profile", patientTypeLabel(mDraft.patientType), [](lv_event_t *e) {
                auto *self = static_cast<SafetyLimitsScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->mViewMode = ViewMode::EDIT_PATIENT_TYPE;
                    self->rebuildView();
                }
            });

        char valBuf[24];
        snprintf(valBuf, sizeof(valBuf), "%.1f U", static_cast<double>(mDraft.maxSingleBolusUnits));
        addSettingsRow(list, this, "Max Bolus", valBuf, [](lv_event_t *e) {
            auto *self = static_cast<SafetyLimitsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->mEditingField = LimitField::MAX_BOLUS;
                self->mViewMode = ViewMode::EDIT_LIMIT;
                self->rebuildView();
            }
        });

        snprintf(valBuf, sizeof(valBuf), "%.1f U/h", static_cast<double>(mDraft.maxBasalRateUph));
        addSettingsRow(list, this, "Max Basal", valBuf, [](lv_event_t *e) {
            auto *self = static_cast<SafetyLimitsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->mEditingField = LimitField::MAX_BASAL;
                self->mViewMode = ViewMode::EDIT_LIMIT;
                self->rebuildView();
            }
        });

        snprintf(valBuf, sizeof(valBuf), "%.1f U", static_cast<double>(mDraft.maxHourlyDeliveryUnits));
        addSettingsRow(list, this, "Max Hourly", valBuf, [](lv_event_t *e) {
            auto *self = static_cast<SafetyLimitsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->mEditingField = LimitField::MAX_HOURLY;
                self->mViewMode = ViewMode::EDIT_LIMIT;
                self->rebuildView();
            }
        });

        snprintf(valBuf, sizeof(valBuf), "%.0f U", static_cast<double>(mDraft.lowReservoirWarningUnits));
        addSettingsRow(list, this, "Low Reservoir", valBuf, [](lv_event_t *e) {
            auto *self = static_cast<SafetyLimitsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->mEditingField = LimitField::LOW_RESERVOIR;
                self->mViewMode = ViewMode::EDIT_LIMIT;
                self->rebuildView();
            }
        });

        if (isDirty() && mDraft.isValid())
        {
            const bool raises = mDraft.raisesRiskComparedTo(mOriginal);
            mPrimaryBtn =
                addSettingsRow(list, this, "Save Limits", raises ? "Hold 1.5s" : "Confirm", [](lv_event_t *e) {
                    auto *self = static_cast<SafetyLimitsScreen *>(lv_event_get_user_data(e));
                    if (self == nullptr || !self->mDraft.isValid())
                    {
                        return;
                    }
                    if (self->mDraft.raisesRiskComparedTo(self->mOriginal))
                    {
                        if (self->mCallbacks.onRequestHoldConfirm != nullptr)
                        {
                            self->mCallbacks.onRequestHoldConfirm(self->mCallbacks.userData, self->mDraft);
                        }
                    }
                    else
                    {
                        self->mViewMode = ViewMode::CONFIRM_SAVE;
                        self->rebuildView();
                    }
                });
            lv_group_focus_obj(mPrimaryBtn);
            updateListCounterForRow(mPrimaryBtn);
        }
        else if (profileRow != nullptr)
        {
            lv_group_focus_obj(profileRow);
            updateListCounterForRow(profileRow);
        }
    }

    void SafetyLimitsScreen::buildPatientTypeView()
    {
        lv_obj_t *counter = nullptr;
        createSettingsHeader(
            mRoot, this, "Patient Profile",
            [](lv_event_t *e) {
                auto *self = static_cast<SafetyLimitsScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->mViewMode = ViewMode::OVERVIEW;
                    self->rebuildView();
                }
            },
            nullptr, &counter);

        lv_obj_t *list = createScrollList(mRoot, counter);

        lv_obj_t *childBtn = addSettingsRow(list, this, "Child", "5U / 2U/h", [](lv_event_t *e) {
            auto *self = static_cast<SafetyLimitsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->applyPatientType(PatientType::CHILD);
                self->mViewMode = ViewMode::OVERVIEW;
                self->rebuildView();
            }
        });

        lv_obj_t *adultBtn = addSettingsRow(list, this, "Adult", "17U / 10U/h", [](lv_event_t *e) {
            auto *self = static_cast<SafetyLimitsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->applyPatientType(PatientType::ADULT);
                self->mViewMode = ViewMode::OVERVIEW;
                self->rebuildView();
            }
        });

        lv_obj_t *irBtn = addSettingsRow(list, this, "Insulin Res.", "60U / 25U/h", [](lv_event_t *e) {
            auto *self = static_cast<SafetyLimitsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->applyPatientType(PatientType::INSULIN_RESISTANT);
                self->mViewMode = ViewMode::OVERVIEW;
                self->rebuildView();
            }
        });

        lv_obj_t *focusTarget = (mDraft.patientType == PatientType::CHILD)               ? childBtn
                                : (mDraft.patientType == PatientType::INSULIN_RESISTANT) ? irBtn
                                                                                         : adultBtn;
        lv_group_focus_obj(focusTarget);
        updateListCounterForRow(focusTarget);
    }

    void SafetyLimitsScreen::buildEditLimitView()
    {
        const PatientTypeCeilings ceilings = SafetyLimits::ceilingsFor(mDraft.patientType);
        char headerBuf[32];
        const char *unitText = "U";
        int32_t minVal = 5;
        int32_t maxVal = floatToDeci(ceilings.maxSingleBolusUnits);
        int32_t curVal = floatToDeci(mDraft.maxSingleBolusUnits);
        uint32_t digitCount = 3U;
        uint32_t sepPos = 2U;

        switch (mEditingField)
        {
        case LimitField::MAX_BOLUS:
            snprintf(headerBuf, sizeof(headerBuf), "Max Bolus (<=%.0fU)",
                     static_cast<double>(ceilings.maxSingleBolusUnits));
            unitText = "U";
            minVal = 5;
            maxVal = floatToDeci(ceilings.maxSingleBolusUnits);
            curVal = floatToDeci(mDraft.maxSingleBolusUnits);
            break;
        case LimitField::MAX_BASAL:
            snprintf(headerBuf, sizeof(headerBuf), "Max Basal (<=%.0f)", static_cast<double>(ceilings.maxBasalRateUph));
            unitText = "U/h";
            minVal = 1;
            maxVal = floatToDeci(ceilings.maxBasalRateUph);
            curVal = floatToDeci(mDraft.maxBasalRateUph);
            break;
        case LimitField::MAX_HOURLY:
            snprintf(headerBuf, sizeof(headerBuf), "Max 1h (<=%.0fU)",
                     static_cast<double>(ceilings.maxHourlyDeliveryUnits));
            unitText = "U";
            minVal = 5;
            maxVal = floatToDeci(ceilings.maxHourlyDeliveryUnits);
            curVal = floatToDeci(mDraft.maxHourlyDeliveryUnits);
            break;
        case LimitField::LOW_RESERVOIR:
            snprintf(headerBuf, sizeof(headerBuf), "Low Reservoir (0..100)");
            unitText = "U";
            minVal = 0;
            maxVal = static_cast<int32_t>(SafetyLimits::HARD_MAX_LOW_RESERVOIR_WARNING_U);
            curVal = static_cast<int32_t>(std::lround(static_cast<double>(mDraft.lowReservoirWarningUnits)));
            digitCount = 3U;
            sepPos = 0U;
            break;
        }

        createSettingsHeader(mRoot, this, headerBuf, [](lv_event_t *e) {
            auto *self = static_cast<SafetyLimitsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->mViewMode = ViewMode::OVERVIEW;
                self->rebuildView();
            }
        });

        lv_obj_t *row = lv_obj_create(mRoot);
        lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_grow(row, 1);
        lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_border_width(row, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_hor(row, 6, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(row, 2, LV_PART_MAIN);
        lv_obj_set_style_pad_gap(row, 8, LV_PART_MAIN);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_scrollable(row, false);

        mSpinbox = lv_spinbox_create(row);
        lv_spinbox_set_range(mSpinbox, minVal, maxVal);
        lv_spinbox_set_digit_format(mSpinbox, digitCount, sepPos);
        lv_spinbox_set_rollover(mSpinbox, false);
        lv_spinbox_set_value(mSpinbox, std::clamp(curVal, minVal, maxVal));
        lv_spinbox_set_cursor_pos(mSpinbox, (sepPos > 0U) ? 1U : 0U);
        lv_obj_set_width(mSpinbox, 88);
        styleStandardSpinbox(mSpinbox, fontLg());

        lv_obj_t *unitLabel = lv_label_create(row);
        lv_label_set_text(unitLabel, unitText);
        lv_obj_set_style_text_font(unitLabel, fontSm(), LV_PART_MAIN);
        lv_obj_set_style_text_color(unitLabel, colorTextMuted(), LV_PART_MAIN);

        mPrimaryBtn = lv_button_create(row);
        styleActionButton(mPrimaryBtn, false);
        lv_obj_set_size(mPrimaryBtn, ACTION_BTN_INLINE_WIDTH, ACTION_BTN_HEIGHT);
        lv_obj_t *okLbl = lv_label_create(mPrimaryBtn);
        lv_label_set_text(okLbl, "OK");
        lv_obj_center(okLbl);
        lv_obj_add_event_cb(
            mPrimaryBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<SafetyLimitsScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->commitSpinboxValue();
                    self->mViewMode = ViewMode::OVERVIEW;
                    self->rebuildView();
                }
            },
            LV_EVENT_CLICKED, this);

        lv_group_focus_obj(mSpinbox);
    }

    void SafetyLimitsScreen::buildConfirmSaveView()
    {
        lv_obj_set_layout(mRoot, LV_LAYOUT_NONE);

        lv_obj_t *title = lv_label_create(mRoot);
        lv_label_set_text(title, "Save Safety Limits?");
        lv_obj_set_style_text_font(title, fontSm(), LV_PART_MAIN);
        lv_obj_set_style_text_color(title, colorViolet(), LV_PART_MAIN);
        lv_obj_set_pos(title, 8, 6);

        char mainBuf[36];
        snprintf(mainBuf, sizeof(mainBuf), "%s  B:%.1f  R:%.1f", patientTypeLabel(mDraft.patientType),
                 static_cast<double>(mDraft.maxSingleBolusUnits), static_cast<double>(mDraft.maxBasalRateUph));
        lv_obj_t *summary = lv_label_create(mRoot);
        lv_label_set_text(summary, mainBuf);
        lv_obj_set_style_text_font(summary, fontSm(), LV_PART_MAIN);
        lv_obj_set_style_text_color(summary, colorTextPrimary(), LV_PART_MAIN);
        lv_obj_set_pos(summary, 8, 28);

        char subBuf[36];
        snprintf(subBuf, sizeof(subBuf), "1h: %.1f U  Low: %.0f U", static_cast<double>(mDraft.maxHourlyDeliveryUnits),
                 static_cast<double>(mDraft.lowReservoirWarningUnits));
        lv_obj_t *detail = lv_label_create(mRoot);
        lv_label_set_text(detail, subBuf);
        lv_obj_set_style_text_font(detail, fontXs(), LV_PART_MAIN);
        lv_obj_set_style_text_color(detail, colorTextMuted(), LV_PART_MAIN);
        lv_obj_set_pos(detail, 8, 54);

        mPrimaryBtn = createActionBtn(
            mRoot, "Save", false, ACTION_COL_X, ACTION_TOP_Y, ACTION_BTN_WIDTH, ACTION_BTN_HEIGHT,
            [](lv_event_t *e) {
                auto *self = static_cast<SafetyLimitsScreen *>(lv_event_get_user_data(e));
                if (self != nullptr && self->mCallbacks.onSaveLimits != nullptr)
                {
                    self->mCallbacks.onSaveLimits(self->mCallbacks.userData, self->mDraft);
                }
            },
            this);

        createActionBtn(
            mRoot, "Back", false, ACTION_COL_X, ACTION_BOT_Y, ACTION_BTN_WIDTH, ACTION_BTN_HEIGHT,
            [](lv_event_t *e) {
                auto *self = static_cast<SafetyLimitsScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->mViewMode = ViewMode::OVERVIEW;
                    self->rebuildView();
                }
            },
            this);

        lv_group_focus_obj(mPrimaryBtn);
    }
} // namespace hmi_ui
