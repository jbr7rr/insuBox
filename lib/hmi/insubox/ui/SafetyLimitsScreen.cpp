#include "SafetyLimitsScreen.h"
#include "UiTheme.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace hmi_ui
{
    namespace
    {
        bool sStylesInit = false;
        lv_style_t sRowBtnStyle{};
        lv_style_t sRowBtnFocusStyle{};
        lv_style_t sRowBtnPressStyle{};
        lv_style_t sRowLeftStyle{};
        lv_style_t sRowRightStyle{};

        void ensureStyles()
        {
            if (sStylesInit)
            {
                return;
            }
            sStylesInit = true;

            lv_style_init(&sRowBtnStyle);
            lv_style_set_bg_opa(&sRowBtnStyle, LV_OPA_TRANSP);
            lv_style_set_shadow_opa(&sRowBtnStyle, LV_OPA_TRANSP);
            lv_style_set_border_width(&sRowBtnStyle, 0);
            lv_style_set_radius(&sRowBtnStyle, 4);
            lv_style_set_text_color(&sRowBtnStyle, colorTextPrimary());
            lv_style_set_pad_hor(&sRowBtnStyle, 8);
            lv_style_set_pad_ver(&sRowBtnStyle, 3);
            lv_style_set_layout(&sRowBtnStyle, LV_LAYOUT_FLEX);
            lv_style_set_flex_flow(&sRowBtnStyle, LV_FLEX_FLOW_ROW);
            lv_style_set_flex_main_place(&sRowBtnStyle, LV_FLEX_ALIGN_SPACE_BETWEEN);
            lv_style_set_flex_cross_place(&sRowBtnStyle, LV_FLEX_ALIGN_CENTER);
            lv_style_set_flex_track_place(&sRowBtnStyle, LV_FLEX_ALIGN_CENTER);

            lv_style_init(&sRowBtnFocusStyle);
            lv_style_set_bg_opa(&sRowBtnFocusStyle, LV_OPA_40);
            lv_style_set_bg_color(&sRowBtnFocusStyle, colorAccent());
            lv_style_set_outline_width(&sRowBtnFocusStyle, 1);
            lv_style_set_outline_color(&sRowBtnFocusStyle, colorCyan());
            lv_style_set_outline_pad(&sRowBtnFocusStyle, 0);

            lv_style_init(&sRowBtnPressStyle);
            lv_style_set_bg_opa(&sRowBtnPressStyle, LV_OPA_70);
            lv_style_set_bg_color(&sRowBtnPressStyle, colorAccent());

            lv_style_init(&sRowLeftStyle);
            lv_style_set_text_font(&sRowLeftStyle, fontSm());

            lv_style_init(&sRowRightStyle);
            lv_style_set_text_font(&sRowRightStyle, fontSm());
            lv_style_set_text_color(&sRowRightStyle, colorViolet());
        }

        void styleLimitSpinbox(lv_obj_t *spinbox)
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

        int32_t floatToDeci(float value)
        {
            return static_cast<int32_t>(std::lround(static_cast<double>(value) * 10.0));
        }

        lv_obj_t *createScrollList(lv_obj_t *root)
        {
            lv_obj_t *list = lv_obj_create(root);
            lv_obj_set_width(list, lv_pct(100));
            lv_obj_set_flex_grow(list, 1);
            lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, LV_PART_MAIN);
            lv_obj_set_style_border_width(list, 0, LV_PART_MAIN);
            lv_obj_set_style_pad_all(list, 0, LV_PART_MAIN);
            lv_obj_set_style_pad_gap(list, 2, LV_PART_MAIN);
            lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
            lv_obj_set_scroll_dir(list, LV_DIR_VER);
            return list;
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
        ensureStyles();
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

    lv_obj_t *SafetyLimitsScreen::createHeader(const char *title, lv_event_cb_t backCb)
    {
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
        lv_obj_add_event_cb(backBtn, backCb, LV_EVENT_CLICKED, this);

        lv_obj_t *titleLabel = lv_label_create(header);
        lv_label_set_text(titleLabel, title);
        lv_obj_set_style_text_font(titleLabel, fontSm(), LV_PART_MAIN);
        lv_obj_set_style_text_color(titleLabel, colorViolet(), LV_PART_MAIN);
        return backBtn;
    }

    lv_obj_t *SafetyLimitsScreen::addRow(lv_obj_t *list, const char *leftText, const char *rightText,
                                         lv_event_cb_t clickCb)
    {
        lv_obj_t *btn = lv_button_create(list);
        lv_obj_remove_style_all(btn);
        lv_obj_add_style(btn, &sRowBtnStyle, LV_PART_MAIN);
        lv_obj_add_style(btn, &sRowBtnFocusStyle, LV_PART_MAIN | LV_STATE_FOCUSED);
        lv_obj_add_style(btn, &sRowBtnPressStyle, LV_PART_MAIN | LV_STATE_PRESSED);
        lv_obj_set_size(btn, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_scroll_on_focus(btn, true);

        lv_obj_t *left = lv_label_create(btn);
        lv_obj_add_style(left, &sRowLeftStyle, LV_PART_MAIN);
        lv_label_set_text(left, leftText);

        lv_obj_t *right = lv_label_create(btn);
        lv_obj_add_style(right, &sRowRightStyle, LV_PART_MAIN);
        lv_label_set_text(right, rightText);

        lv_obj_add_event_cb(btn, clickCb, LV_EVENT_CLICKED, this);
        return btn;
    }

    void SafetyLimitsScreen::buildUnavailableView()
    {
        lv_obj_t *backBtn = createHeader("Safety Limits", [](lv_event_t *e) {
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
        createHeader("Safety Limits", [](lv_event_t *e) {
            auto *self = static_cast<SafetyLimitsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr && self->mCallbacks.onClose != nullptr)
            {
                self->mCallbacks.onClose(self->mCallbacks.userData);
            }
        });

        lv_obj_t *list = createScrollList(mRoot);

        lv_obj_t *profileRow = addRow(list, "Profile", patientTypeLabel(mDraft.patientType), [](lv_event_t *e) {
            auto *self = static_cast<SafetyLimitsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->mViewMode = ViewMode::EDIT_PATIENT_TYPE;
                self->rebuildView();
            }
        });

        char valBuf[24];
        snprintf(valBuf, sizeof(valBuf), "%.1f U", static_cast<double>(mDraft.maxSingleBolusUnits));
        addRow(list, "Max Bolus", valBuf, [](lv_event_t *e) {
            auto *self = static_cast<SafetyLimitsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->mEditingField = LimitField::MAX_BOLUS;
                self->mViewMode = ViewMode::EDIT_LIMIT;
                self->rebuildView();
            }
        });

        snprintf(valBuf, sizeof(valBuf), "%.1f U/h", static_cast<double>(mDraft.maxBasalRateUph));
        addRow(list, "Max Basal", valBuf, [](lv_event_t *e) {
            auto *self = static_cast<SafetyLimitsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->mEditingField = LimitField::MAX_BASAL;
                self->mViewMode = ViewMode::EDIT_LIMIT;
                self->rebuildView();
            }
        });

        snprintf(valBuf, sizeof(valBuf), "%.1f U", static_cast<double>(mDraft.maxHourlyDeliveryUnits));
        addRow(list, "Max Hourly", valBuf, [](lv_event_t *e) {
            auto *self = static_cast<SafetyLimitsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->mEditingField = LimitField::MAX_HOURLY;
                self->mViewMode = ViewMode::EDIT_LIMIT;
                self->rebuildView();
            }
        });

        snprintf(valBuf, sizeof(valBuf), "%.0f U", static_cast<double>(mDraft.lowReservoirWarningUnits));
        addRow(list, "Low Resv", valBuf, [](lv_event_t *e) {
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
            mPrimaryBtn = addRow(list, "Save Limits", raises ? "Hold 1.5s" : "Confirm", [](lv_event_t *e) {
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
        }
        else if (profileRow != nullptr)
        {
            lv_group_focus_obj(profileRow);
        }
    }

    void SafetyLimitsScreen::buildPatientTypeView()
    {
        createHeader("Patient Profile", [](lv_event_t *e) {
            auto *self = static_cast<SafetyLimitsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->mViewMode = ViewMode::OVERVIEW;
                self->rebuildView();
            }
        });

        lv_obj_t *list = createScrollList(mRoot);

        lv_obj_t *childBtn = addRow(list, "Child", "5U / 2U/h", [](lv_event_t *e) {
            auto *self = static_cast<SafetyLimitsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->applyPatientType(PatientType::CHILD);
                self->mViewMode = ViewMode::OVERVIEW;
                self->rebuildView();
            }
        });

        lv_obj_t *adultBtn = addRow(list, "Adult", "17U / 10U/h", [](lv_event_t *e) {
            auto *self = static_cast<SafetyLimitsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->applyPatientType(PatientType::ADULT);
                self->mViewMode = ViewMode::OVERVIEW;
                self->rebuildView();
            }
        });

        lv_obj_t *irBtn = addRow(list, "Insulin Res.", "60U / 25U/h", [](lv_event_t *e) {
            auto *self = static_cast<SafetyLimitsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->applyPatientType(PatientType::INSULIN_RESISTANT);
                self->mViewMode = ViewMode::OVERVIEW;
                self->rebuildView();
            }
        });

        if (mDraft.patientType == PatientType::CHILD)
        {
            lv_group_focus_obj(childBtn);
        }
        else if (mDraft.patientType == PatientType::INSULIN_RESISTANT)
        {
            lv_group_focus_obj(irBtn);
        }
        else
        {
            lv_group_focus_obj(adultBtn);
        }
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
            snprintf(headerBuf, sizeof(headerBuf), "Low Resv (0..100)");
            unitText = "U";
            minVal = 0;
            maxVal = static_cast<int32_t>(SafetyLimits::HARD_MAX_LOW_RESERVOIR_WARNING_U);
            curVal = static_cast<int32_t>(std::lround(static_cast<double>(mDraft.lowReservoirWarningUnits)));
            digitCount = 3U;
            sepPos = 0U;
            break;
        }

        createHeader(headerBuf, [](lv_event_t *e) {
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
        styleLimitSpinbox(mSpinbox);

        lv_obj_t *unitLabel = lv_label_create(row);
        lv_label_set_text(unitLabel, unitText);
        lv_obj_set_style_text_font(unitLabel, fontSm(), LV_PART_MAIN);
        lv_obj_set_style_text_color(unitLabel, colorTextMuted(), LV_PART_MAIN);

        mPrimaryBtn = lv_button_create(row);
        styleActionButton(mPrimaryBtn, false);
        lv_obj_set_style_pad_hor(mPrimaryBtn, 12, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(mPrimaryBtn, 4, LV_PART_MAIN);
        lv_label_set_text(lv_label_create(mPrimaryBtn), "OK");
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
        createHeader("Save Limits?", [](lv_event_t *e) {
            auto *self = static_cast<SafetyLimitsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->mViewMode = ViewMode::OVERVIEW;
                self->rebuildView();
            }
        });

        lv_obj_t *summary = lv_label_create(mRoot);
        char buf[64];
        snprintf(buf, sizeof(buf), "%s  B:%.1f  R:%.1f  1h:%.1f", patientTypeLabel(mDraft.patientType),
                 static_cast<double>(mDraft.maxSingleBolusUnits), static_cast<double>(mDraft.maxBasalRateUph),
                 static_cast<double>(mDraft.maxHourlyDeliveryUnits));
        lv_label_set_text(summary, buf);
        lv_obj_set_style_text_font(summary, fontXs(), LV_PART_MAIN);
        lv_obj_set_style_text_color(summary, colorTextPrimary(), LV_PART_MAIN);
        lv_obj_set_style_pad_hor(summary, 4, LV_PART_MAIN);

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
        lv_obj_set_style_pad_hor(mPrimaryBtn, 14, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(mPrimaryBtn, 3, LV_PART_MAIN);
        lv_label_set_text(lv_label_create(mPrimaryBtn), "Save");
        lv_obj_add_event_cb(
            mPrimaryBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<SafetyLimitsScreen *>(lv_event_get_user_data(e));
                if (self != nullptr && self->mCallbacks.onSaveLimits != nullptr)
                {
                    self->mCallbacks.onSaveLimits(self->mCallbacks.userData, self->mDraft);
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
                auto *self = static_cast<SafetyLimitsScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->mViewMode = ViewMode::OVERVIEW;
                    self->rebuildView();
                }
            },
            LV_EVENT_CLICKED, this);

        lv_group_focus_obj(mPrimaryBtn);
    }
} // namespace hmi_ui
