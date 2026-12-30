#include "AlarmOverlay.h"
#include "UiTheme.h"

namespace hmi_ui
{
    lv_color_t AlarmOverlay::severityColor(AlarmSeverity severity)
    {
        switch (severity)
        {
        case AlarmSeverity::CRITICAL:
            return colorRed();
        case AlarmSeverity::INFO:
            return colorCyan();
        case AlarmSeverity::WARNING:
        default:
            return colorAmber();
        }
    }

    const char *AlarmOverlay::severityGlyph(AlarmSeverity severity)
    {
        return (severity == AlarmSeverity::INFO) ? "i" : "!";
    }

    void AlarmOverlay::show(lv_obj_t *parent, lv_indev_t *inputDevice, const AlarmOverlayContent &content,
                            const AlarmOverlayCallbacks &callbacks)
    {
        close();
        if (parent == nullptr)
        {
            return;
        }

        mInputDevice = inputDevice;
        mCallbacks = callbacks;
        const lv_color_t accent = severityColor(content.severity);

        mRoot = lv_obj_create(parent);
        lv_obj_remove_style_all(mRoot);
        lv_obj_set_size(mRoot, DISPLAY_WIDTH, DISPLAY_HEIGHT);
        lv_obj_set_pos(mRoot, 0, 0);
        lv_obj_set_style_bg_color(mRoot, colorBg(), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(mRoot, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_width(mRoot, 2, LV_PART_MAIN);
        lv_obj_set_style_border_color(mRoot, accent, LV_PART_MAIN);
        lv_obj_set_style_radius(mRoot, 4, LV_PART_MAIN);
        lv_obj_set_scrollable(mRoot, false);

        lv_obj_add_event_cb(
            mRoot,
            [](lv_event_t *e) {
                auto *self = static_cast<AlarmOverlay *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->detachGroup();
                    self->mRoot = nullptr;
                    self->mActionBtn = nullptr;
                    self->mSecondaryBtn = nullptr;
                }
            },
            LV_EVENT_DELETE, this);

        // Left severity icon badge
        lv_obj_t *iconBox = lv_obj_create(mRoot);
        lv_obj_remove_style_all(iconBox);
        lv_obj_set_size(iconBox, 34, 44);
        lv_obj_set_pos(iconBox, 8, 16);
        lv_obj_set_style_bg_color(iconBox, accent, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(iconBox, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_radius(iconBox, 6, LV_PART_MAIN);

        lv_obj_t *glyph = lv_label_create(iconBox);
        lv_label_set_text(glyph, severityGlyph(content.severity));
        lv_obj_set_style_text_font(glyph, fontXl(), LV_PART_MAIN);
        lv_obj_set_style_text_color(glyph, colorBg(), LV_PART_MAIN);
        lv_obj_center(glyph);

        // Optional count / status badge at top-right of text pane
        const bool hasBadge = (content.badge != nullptr && content.badge[0] != '\0');
        const int32_t titleWidth = hasBadge ? 124 : 158;

        lv_obj_t *titleLabel = lv_label_create(mRoot);
        lv_label_set_text(titleLabel, (content.title != nullptr) ? content.title : "Pump Alert");
        lv_obj_set_style_text_font(titleLabel, fontSm(), LV_PART_MAIN);
        lv_obj_set_style_text_color(titleLabel, colorTextPrimary(), LV_PART_MAIN);
        lv_obj_set_width(titleLabel, titleWidth);
        lv_obj_set_height(titleLabel, lv_font_get_line_height(fontSm()));
        lv_label_set_long_mode(titleLabel, LV_LABEL_LONG_DOT);
        lv_obj_set_pos(titleLabel, 50, 10);

        if (hasBadge)
        {
            lv_obj_t *badgeLabel = lv_label_create(mRoot);
            lv_label_set_text(badgeLabel, content.badge);
            lv_obj_set_style_text_font(badgeLabel, fontXs(), LV_PART_MAIN);
            lv_obj_set_style_text_color(badgeLabel, accent, LV_PART_MAIN);
            lv_obj_set_pos(badgeLabel, 178, 12);
        }

        // Actionable detail text (up to 2 lines)
        lv_obj_t *detailLabel = lv_label_create(mRoot);
        lv_label_set_text(detailLabel, (content.detail != nullptr) ? content.detail : "");
        lv_obj_set_style_text_font(detailLabel, fontXs(), LV_PART_MAIN);
        lv_obj_set_style_text_color(detailLabel, colorTextMuted(), LV_PART_MAIN);
        lv_obj_set_width(detailLabel, 160);
        lv_label_set_long_mode(detailLabel, LV_LABEL_LONG_WRAP);
        lv_obj_set_pos(detailLabel, 50, 34);

        // Right-side primary button (and optional secondary Cancel button)
        const bool hasSecondary = (content.secondaryButtonText != nullptr && content.secondaryButtonText[0] != '\0');
        mActionBtn = lv_button_create(mRoot);
        styleActionButton(mActionBtn, content.severity == AlarmSeverity::CRITICAL);
        lv_obj_set_style_border_color(mActionBtn, accent, LV_STATE_FOCUSED);
        lv_obj_set_style_text_color(mActionBtn, accent, LV_STATE_FOCUSED);
        lv_obj_set_size(mActionBtn, ACTION_BTN_WIDTH, ACTION_BTN_HEIGHT);
        lv_obj_set_pos(mActionBtn, ACTION_COL_X, hasSecondary ? ACTION_TOP_Y : ACTION_MID_Y);

        lv_obj_t *btnLabel = lv_label_create(mActionBtn);
        lv_label_set_text(btnLabel, (content.buttonText != nullptr) ? content.buttonText : "Ack");
        lv_obj_center(btnLabel);

        lv_obj_add_event_cb(
            mActionBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<AlarmOverlay *>(lv_event_get_user_data(e));
                if (self == nullptr)
                {
                    return;
                }
                auto cb = self->mCallbacks.onDismiss;
                void *ud = self->mCallbacks.userData;
                self->close();
                if (cb != nullptr)
                {
                    cb(ud);
                }
            },
            LV_EVENT_CLICKED, this);

        mSecondaryBtn = nullptr;
        if (hasSecondary)
        {
            mSecondaryBtn = lv_button_create(mRoot);
            styleActionButton(mSecondaryBtn, false);
            lv_obj_set_size(mSecondaryBtn, ACTION_BTN_WIDTH, ACTION_BTN_HEIGHT);
            lv_obj_set_pos(mSecondaryBtn, ACTION_COL_X, ACTION_BOT_Y);
            lv_obj_t *secLabel = lv_label_create(mSecondaryBtn);
            lv_label_set_text(secLabel, content.secondaryButtonText);
            lv_obj_center(secLabel);

            lv_obj_add_event_cb(
                mSecondaryBtn,
                [](lv_event_t *e) {
                    auto *self = static_cast<AlarmOverlay *>(lv_event_get_user_data(e));
                    if (self == nullptr)
                    {
                        return;
                    }
                    auto cb = self->mCallbacks.onSecondary;
                    void *ud = self->mCallbacks.userData;
                    self->close();
                    if (cb != nullptr)
                    {
                        cb(ud);
                    }
                },
                LV_EVENT_CLICKED, this);
        }

        mOverlayGroup = lv_group_create();
        if (mOverlayGroup != nullptr)
        {
            lv_group_add_obj(mOverlayGroup, mActionBtn);
            if (mSecondaryBtn != nullptr)
            {
                lv_group_add_obj(mOverlayGroup, mSecondaryBtn);
            }
            if (mInputDevice != nullptr)
            {
                if (lv_indev_get_state(mInputDevice) == LV_INDEV_STATE_PRESSED)
                {
                    lv_indev_wait_release(mInputDevice);
                }
                lv_indev_set_group(mInputDevice, mOverlayGroup);
            }
            lv_group_focus_obj(mActionBtn);
        }
    }

    void AlarmOverlay::close()
    {
        detachGroup();
        if (mRoot != nullptr)
        {
            lv_obj_t *root = mRoot;
            mRoot = nullptr;
            mActionBtn = nullptr;
            mSecondaryBtn = nullptr;
            lv_obj_del(root);
        }
    }

    void AlarmOverlay::detachGroup()
    {
        if (mOverlayGroup != nullptr)
        {
            if (mInputDevice != nullptr)
            {
                lv_indev_set_group(mInputDevice, lv_group_get_default());
            }
            lv_group_delete(mOverlayGroup);
            mOverlayGroup = nullptr;
        }
    }
} // namespace hmi_ui
