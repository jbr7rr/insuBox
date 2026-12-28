#include "SettingsWidgets.h"
#include "UiTheme.h"

namespace hmi_ui
{
    namespace
    {
        bool sSettingsStylesInit = false;
        lv_style_t sRowBtnStyle{};
        lv_style_t sRowBtnFocusStyle{};
        lv_style_t sRowBtnPressStyle{};
        lv_style_t sRowLeftStyle{};
        lv_style_t sRowRightStyle{};

        void ensureSettingsStyles()
        {
            if (sSettingsStylesInit)
            {
                return;
            }
            sSettingsStylesInit = true;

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
    } // namespace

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

    void addSeparatorLabel(lv_obj_t *parent, const char *text)
    {
        lv_obj_t *lbl = lv_label_create(parent);
        lv_label_set_text(lbl, text);
        lv_obj_set_style_text_font(lbl, fontSm(), LV_PART_MAIN);
        lv_obj_set_style_text_color(lbl, colorTextMuted(), LV_PART_MAIN);
    }

    lv_obj_t *createSettingsHeader(lv_obj_t *root, void *userData, const char *title, lv_event_cb_t backCb,
                                   lv_obj_t **outTitle)
    {
        lv_obj_t *header = lv_obj_create(root);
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
        lv_obj_add_event_cb(backBtn, backCb, LV_EVENT_CLICKED, userData);

        lv_obj_t *titleLabel = lv_label_create(header);
        lv_label_set_text(titleLabel, title);
        lv_obj_set_style_text_font(titleLabel, fontSm(), LV_PART_MAIN);
        lv_obj_set_style_text_color(titleLabel, colorViolet(), LV_PART_MAIN);
        if (outTitle != nullptr)
        {
            *outTitle = titleLabel;
        }
        return backBtn;
    }

    lv_obj_t *addSettingsRow(lv_obj_t *list, void *userData, const char *leftText, const char *rightText,
                             lv_event_cb_t clickCb, lv_obj_t **outRightLabel)
    {
        ensureSettingsStyles();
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
        if (outRightLabel != nullptr)
        {
            *outRightLabel = right;
        }

        lv_obj_add_event_cb(btn, clickCb, LV_EVENT_CLICKED, userData);
        return btn;
    }
} // namespace hmi_ui
