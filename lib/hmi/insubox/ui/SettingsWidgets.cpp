#include "SettingsWidgets.h"
#include "UiTheme.h"

#include <algorithm>
#include <cmath>

namespace hmi_ui
{
    namespace
    {
        bool sSettingsStylesInit = false;
        lv_style_t sRowBtnStyle{};
        lv_style_t sRowBtnFocusStyle{};
        lv_style_t sRowBtnDangerFocusStyle{};
        lv_style_t sRowBtnPressStyle{};
        lv_style_t sRowLeftStyle{};
        lv_style_t sRowLeftMutedStyle{};
        lv_style_t sRowLeftDangerStyle{};
        lv_style_t sRowRightStyle{};
        lv_style_t sRowRightPrimaryStyle{};

        void ensureSettingsStyles()
        {
            if (sSettingsStylesInit)
            {
                return;
            }
            sSettingsStylesInit = true;

            lv_style_init(&sRowBtnStyle);
            lv_style_set_width(&sRowBtnStyle, lv_pct(100));
            lv_style_set_height(&sRowBtnStyle, 18);
            lv_style_set_bg_opa(&sRowBtnStyle, LV_OPA_TRANSP);
            lv_style_set_shadow_opa(&sRowBtnStyle, LV_OPA_TRANSP);
            lv_style_set_border_width(&sRowBtnStyle, 2);
            lv_style_set_border_opa(&sRowBtnStyle, LV_OPA_TRANSP);
            lv_style_set_radius(&sRowBtnStyle, 3);
            lv_style_set_text_color(&sRowBtnStyle, colorTextPrimary());
            lv_style_set_pad_hor(&sRowBtnStyle, 6);
            lv_style_set_pad_ver(&sRowBtnStyle, 0);
            lv_style_set_layout(&sRowBtnStyle, LV_LAYOUT_FLEX);
            lv_style_set_flex_flow(&sRowBtnStyle, LV_FLEX_FLOW_ROW);
            lv_style_set_flex_main_place(&sRowBtnStyle, LV_FLEX_ALIGN_SPACE_BETWEEN);
            lv_style_set_flex_cross_place(&sRowBtnStyle, LV_FLEX_ALIGN_CENTER);
            lv_style_set_flex_track_place(&sRowBtnStyle, LV_FLEX_ALIGN_CENTER);

            lv_style_init(&sRowBtnFocusStyle);
            lv_style_set_bg_opa(&sRowBtnFocusStyle, LV_OPA_TRANSP);
            lv_style_set_border_opa(&sRowBtnFocusStyle, LV_OPA_COVER);
            lv_style_set_border_color(&sRowBtnFocusStyle, colorViolet());

            lv_style_init(&sRowBtnDangerFocusStyle);
            lv_style_set_bg_opa(&sRowBtnDangerFocusStyle, LV_OPA_TRANSP);
            lv_style_set_border_opa(&sRowBtnDangerFocusStyle, LV_OPA_COVER);
            lv_style_set_border_color(&sRowBtnDangerFocusStyle, colorRed());

            lv_style_init(&sRowBtnPressStyle);
            lv_style_set_border_color(&sRowBtnPressStyle, colorTextPrimary());

            lv_style_init(&sRowLeftStyle);
            lv_style_set_text_font(&sRowLeftStyle, fontXs());
            lv_style_set_text_color(&sRowLeftStyle, colorTextPrimary());

            lv_style_init(&sRowLeftMutedStyle);
            lv_style_set_text_font(&sRowLeftMutedStyle, fontXs());
            lv_style_set_text_color(&sRowLeftMutedStyle, colorTextMuted());

            lv_style_init(&sRowLeftDangerStyle);
            lv_style_set_text_font(&sRowLeftDangerStyle, fontXs());
            lv_style_set_text_color(&sRowLeftDangerStyle, colorRed());

            lv_style_init(&sRowRightStyle);
            lv_style_set_text_font(&sRowRightStyle, fontXs());
            lv_style_set_text_color(&sRowRightStyle, colorViolet());

            lv_style_init(&sRowRightPrimaryStyle);
            lv_style_set_text_font(&sRowRightPrimaryStyle, fontXs());
            lv_style_set_text_color(&sRowRightPrimaryStyle, colorTextPrimary());
        }

        void onRowFocused(lv_event_t *e)
        {
            auto *row = static_cast<lv_obj_t *>(lv_event_get_current_target(e));
            updateListCounterForRow(row);
        }
    } // namespace

    lv_obj_t *createPageRoot(lv_obj_t *parent)
    {
        lv_obj_t *root = lv_obj_create(parent);
        lv_obj_remove_style_all(root);
        lv_obj_set_size(root, DISPLAY_WIDTH, DISPLAY_HEIGHT);
        lv_obj_set_pos(root, 0, 0);
        lv_obj_set_style_bg_color(root, colorBg(), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(root, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_flex_flow(root, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_scrollable(root, false);
        return root;
    }

    void styleCompactSpinbox(lv_obj_t *spinbox, int32_t widthPx)
    {
        lv_obj_set_width(spinbox, widthPx);
        lv_obj_set_style_bg_color(spinbox, colorSurface(), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(spinbox, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_width(spinbox, 1, LV_PART_MAIN);
        lv_obj_set_style_border_color(spinbox, colorDivider(), LV_PART_MAIN);
        lv_obj_set_style_border_color(spinbox, colorViolet(), LV_PART_MAIN | LV_STATE_FOCUSED);
        lv_obj_set_style_border_color(spinbox, colorCyan(), LV_PART_MAIN | LV_STATE_EDITED);
        lv_obj_set_style_radius(spinbox, 3, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(spinbox, 2, LV_PART_MAIN);
        lv_obj_set_style_pad_hor(spinbox, 3, LV_PART_MAIN);
        lv_obj_set_style_text_font(spinbox, fontSm(), LV_PART_MAIN);
        lv_obj_set_style_text_color(spinbox, colorTextPrimary(), LV_PART_MAIN);
        lv_obj_set_style_bg_color(spinbox, colorViolet(), LV_PART_CURSOR);
        lv_obj_set_style_bg_opa(spinbox, LV_OPA_COVER, LV_PART_CURSOR);
        lv_obj_set_style_text_color(spinbox, colorBg(), LV_PART_CURSOR);
    }

    void styleStandardSpinbox(lv_obj_t *spinbox, const lv_font_t *font)
    {
        lv_obj_set_height(spinbox, 34);
        lv_obj_set_style_bg_color(spinbox, colorSurface(), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(spinbox, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_width(spinbox, 2, LV_PART_MAIN);
        lv_obj_set_style_border_color(spinbox, colorDivider(), LV_PART_MAIN);
        lv_obj_set_style_border_color(spinbox, colorViolet(), LV_PART_MAIN | LV_STATE_FOCUSED);
        lv_obj_set_style_border_color(spinbox, colorCyan(), LV_PART_MAIN | LV_STATE_EDITED);
        lv_obj_set_style_radius(spinbox, 4, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(spinbox, 3, LV_PART_MAIN);
        lv_obj_set_style_pad_hor(spinbox, 6, LV_PART_MAIN);
        lv_obj_set_style_text_font(spinbox, font, LV_PART_MAIN);
        lv_obj_set_style_text_align(spinbox, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
        lv_obj_set_style_text_color(spinbox, colorTextPrimary(), LV_PART_MAIN);
        lv_obj_set_style_bg_color(spinbox, colorViolet(), LV_PART_CURSOR);
        lv_obj_set_style_bg_opa(spinbox, LV_OPA_COVER, LV_PART_CURSOR);
        lv_obj_set_style_text_color(spinbox, colorBg(), LV_PART_CURSOR);
    }

    void styleStandardRoller(lv_obj_t *roller)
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

    lv_obj_t *createScrollList(lv_obj_t *root, lv_obj_t *counterLabel)
    {
        lv_obj_t *list = lv_obj_create(root);
        lv_obj_remove_style_all(list);
        lv_obj_set_width(list, lv_pct(100));
        lv_obj_set_flex_grow(list, 1);
        lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_pad_hor(list, 2, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(list, 1, LV_PART_MAIN);
        lv_obj_set_style_pad_gap(list, 1, LV_PART_MAIN);
        lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_scroll_dir(list, LV_DIR_VER);
        lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_OFF);
        lv_obj_set_user_data(list, (counterLabel != nullptr) ? reinterpret_cast<void *>(static_cast<uintptr_t>(1U))
                                                             : nullptr);
        return list;
    }

    void updateListCounterForRow(lv_obj_t *row)
    {
        if (row == nullptr)
        {
            return;
        }
        lv_obj_t *list = lv_obj_get_parent(row);
        if (list == nullptr || lv_obj_get_user_data(list) == nullptr)
        {
            return;
        }
        lv_obj_t *root = lv_obj_get_parent(list);
        if (root == nullptr)
        {
            return;
        }
        lv_obj_t *header = lv_obj_get_child(root, 0);
        if (header == nullptr || header == list || lv_obj_get_child_count(header) < 3U)
        {
            return;
        }
        lv_obj_t *counter = lv_obj_get_child(header, 2);
        if (counter == nullptr)
        {
            return;
        }
        const uint32_t total = lv_obj_get_child_count(list);
        const int32_t idx = lv_obj_get_index(row);
        if (idx >= 0 && total > 0U)
        {
            lv_label_set_text_fmt(counter, "%u/%u", static_cast<unsigned>(idx + 1), static_cast<unsigned>(total));
        }
    }

    void addSeparatorLabel(lv_obj_t *parent, const char *text)
    {
        lv_obj_t *lbl = lv_label_create(parent);
        lv_label_set_text(lbl, text);
        lv_obj_set_style_text_font(lbl, fontSm(), LV_PART_MAIN);
        lv_obj_set_style_text_color(lbl, colorTextMuted(), LV_PART_MAIN);
    }

    lv_obj_t *createSettingsHeader(lv_obj_t *root, void *userData, const char *title, lv_event_cb_t backCb,
                                   lv_obj_t **outTitle, lv_obj_t **outRight)
    {
        lv_obj_t *header = lv_obj_create(root);
        lv_obj_remove_style_all(header);
        lv_obj_set_size(header, lv_pct(100), 18);
        lv_obj_set_style_bg_opa(header, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_border_width(header, 1, LV_PART_MAIN);
        lv_obj_set_style_border_side(header, LV_BORDER_SIDE_BOTTOM, LV_PART_MAIN);
        lv_obj_set_style_border_color(header, colorDivider(), LV_PART_MAIN);
        lv_obj_set_style_pad_hor(header, 2, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(header, 1, LV_PART_MAIN);
        lv_obj_set_style_pad_gap(header, 4, LV_PART_MAIN);
        lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(header, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_scrollable(header, false);

        lv_obj_t *backBtn = lv_button_create(header);
        styleFlatMenuButton(backBtn);
        lv_obj_set_size(backBtn, 22, 15);
        lv_obj_t *backLbl = lv_label_create(backBtn);
        lv_label_set_text(backLbl, LV_SYMBOL_LEFT);
        lv_obj_center(backLbl);
        lv_obj_add_event_cb(backBtn, backCb, LV_EVENT_CLICKED, userData);

        lv_obj_t *titleLabel = lv_label_create(header);
        lv_label_set_text(titleLabel, title);
        lv_obj_set_flex_grow(titleLabel, 1);
        lv_obj_set_style_text_font(titleLabel, fontXs(), LV_PART_MAIN);
        lv_obj_set_style_text_color(titleLabel, colorViolet(), LV_PART_MAIN);
        if (outTitle != nullptr)
        {
            *outTitle = titleLabel;
        }

        if (outRight != nullptr)
        {
            lv_obj_t *rightLabel = lv_label_create(header);
            lv_label_set_text(rightLabel, "");
            lv_obj_set_style_text_font(rightLabel, fontXs(), LV_PART_MAIN);
            lv_obj_set_style_text_color(rightLabel, colorTextMuted(), LV_PART_MAIN);
            lv_obj_set_style_pad_right(rightLabel, 2, LV_PART_MAIN);
            *outRight = rightLabel;
        }
        return backBtn;
    }

    lv_obj_t *addSettingsRow(lv_obj_t *list, void *userData, const char *leftText, const char *rightText,
                             lv_event_cb_t clickCb, lv_obj_t **outRightLabel, bool mutedKey, bool danger)
    {
        ensureSettingsStyles();
        lv_obj_t *btn = lv_button_create(list);
        lv_obj_remove_style_all(btn);
        lv_obj_add_style(btn, &sRowBtnStyle, LV_PART_MAIN);
        lv_obj_add_style(btn, danger ? &sRowBtnDangerFocusStyle : &sRowBtnFocusStyle, LV_PART_MAIN | LV_STATE_FOCUSED);
        lv_obj_add_style(btn, &sRowBtnPressStyle, LV_PART_MAIN | LV_STATE_PRESSED | LV_STATE_FOCUSED);
        lv_obj_set_scroll_on_focus(btn, true);

        lv_obj_t *left = lv_label_create(btn);
        lv_obj_add_style(left, danger ? &sRowLeftDangerStyle : (mutedKey ? &sRowLeftMutedStyle : &sRowLeftStyle),
                         LV_PART_MAIN);
        lv_label_set_text(left, leftText);

        if (rightText != nullptr && (rightText[0] != '\0' || outRightLabel != nullptr))
        {
            lv_obj_t *right = lv_label_create(btn);
            lv_obj_add_style(right, mutedKey ? &sRowRightPrimaryStyle : &sRowRightStyle, LV_PART_MAIN);
            lv_label_set_text(right, rightText);
            if (outRightLabel != nullptr)
            {
                *outRightLabel = right;
            }
        }

        if (clickCb != nullptr)
        {
            lv_obj_add_event_cb(btn, clickCb, LV_EVENT_CLICKED, userData);
        }
        if (lv_obj_get_user_data(list) != nullptr)
        {
            lv_obj_add_event_cb(btn, onRowFocused, LV_EVENT_FOCUSED, nullptr);
        }
        return btn;
    }

    lv_obj_t *createActionBtn(lv_obj_t *parent, const char *text, bool danger, int32_t x, int32_t y, int32_t w,
                              int32_t h, lv_event_cb_t clickCb, void *userData)
    {
        lv_obj_t *btn = lv_button_create(parent);
        styleActionButton(btn, danger);
        lv_obj_set_size(btn, w, h);
        lv_obj_set_pos(btn, x, y);
        lv_obj_t *lbl = lv_label_create(btn);
        lv_label_set_text(lbl, text);
        lv_obj_center(lbl);
        if (clickCb != nullptr)
        {
            lv_obj_add_event_cb(btn, clickCb, LV_EVENT_CLICKED, userData);
        }
        return btn;
    }

    ConfirmDialogButtons buildConfirmDialog(lv_obj_t *parent, const ConfirmDialogConfig &config,
                                            lv_event_cb_t onConfirm, lv_event_cb_t onCancel, void *userData)
    {
        ConfirmDialogButtons buttons{};
        if (parent == nullptr)
        {
            return buttons;
        }
        lv_obj_t *root = (lv_obj_get_parent(parent) == nullptr) ? createPageRoot(parent) : parent;
        lv_obj_set_layout(root, LV_LAYOUT_NONE);

        if (config.title != nullptr)
        {
            lv_obj_t *title = lv_label_create(root);
            lv_label_set_text(title, config.title);
            lv_obj_set_style_text_font(title, fontSm(), LV_PART_MAIN);
            lv_obj_set_style_text_color(title, config.useCustomTitleColor ? config.titleColor : colorViolet(),
                                        LV_PART_MAIN);
            lv_obj_set_pos(title, 8, 6);
        }
        if (config.body != nullptr)
        {
            lv_obj_t *body = lv_label_create(root);
            lv_label_set_text(body, config.body);
            lv_obj_set_style_text_font(body, fontSm(), LV_PART_MAIN);
            lv_obj_set_style_text_color(body, colorTextPrimary(), LV_PART_MAIN);
            lv_obj_set_pos(body, 8, 28);
        }
        if (config.hint != nullptr)
        {
            lv_obj_t *hint = lv_label_create(root);
            lv_label_set_text(hint, config.hint);
            lv_obj_set_style_text_font(hint, fontXs(), LV_PART_MAIN);
            lv_obj_set_style_text_color(hint, config.useCustomHintColor ? config.hintColor : colorTextMuted(),
                                        LV_PART_MAIN);
            lv_obj_set_pos(hint, 8, 54);
        }

        buttons.confirmBtn = createActionBtn(root, config.confirmText, config.confirmDanger, ACTION_COL_X, ACTION_TOP_Y,
                                             ACTION_BTN_WIDTH, ACTION_BTN_HEIGHT, onConfirm, userData);
        buttons.cancelBtn = createActionBtn(root, config.cancelText, false, ACTION_COL_X, ACTION_BOT_Y,
                                            ACTION_BTN_WIDTH, ACTION_BTN_HEIGHT, onCancel, userData);

        if (!config.preserveFocus)
        {
            lv_obj_t *target = config.focusConfirm ? buttons.confirmBtn : buttons.cancelBtn;
            if (target != nullptr)
            {
                lv_group_focus_obj(target);
            }
            lv_group_set_editing(lv_group_get_default(), false);
        }
        return buttons;
    }

    int32_t resolveMaxBasalRateCentiUph(const HmiState &state)
    {
        constexpr float DEFAULT_MAX_BASAL_RATE_UPH = 5.0f;
        float maxRate = DEFAULT_MAX_BASAL_RATE_UPH;
        if (state.hasPumpState && std::isfinite(state.pump.safetyLimits.maxBasalRateUph) &&
            state.pump.safetyLimits.maxBasalRateUph > 0.0f)
        {
            maxRate = std::min(state.pump.safetyLimits.maxBasalRateUph, SafetyLimits::HARD_MAX_BASAL_RATE_UPH);
        }
        const int32_t centi = static_cast<int32_t>(std::floor((maxRate * 100.0f) + 0.5f));
        return std::max<int32_t>(1, centi);
    }
} // namespace hmi_ui
