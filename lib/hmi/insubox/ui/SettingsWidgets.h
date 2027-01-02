#ifndef HMI_UI_SETTINGS_WIDGETS_H
#define HMI_UI_SETTINGS_WIDGETS_H

#include <cstdint>
#include <hmi/HmiState.h>
#include <lvgl.h>

/// Shared UI primitives for headers, 3-row Design K lists, spinboxes, rollers, and action buttons.
namespace hmi_ui
{
    /**
     * @brief Create a full-screen black flex-column page container (`284 x 76 px`, zero padding).
     *
     * @param parent Parent LVGL screen object.
     * @return Created root container.
     */
    lv_obj_t *createPageRoot(lv_obj_t *parent);

    /**
     * @brief Give a spinbox the compact settings style (1 px border, `fontSm`).
     *
     * @param spinbox Spinbox to style.
     * @param widthPx Width in pixels.
     */
    void styleCompactSpinbox(lv_obj_t *spinbox, int32_t widthPx);

    /**
     * @brief Give a numeric spinbox the standard Design K style (2 px border, violet focus, cyan edit).
     *
     * @param spinbox Spinbox to style.
     * @param font Font to use for the digits.
     */
    void styleStandardSpinbox(lv_obj_t *spinbox, const lv_font_t *font);

    /**
     * @brief Give a 1-row roller the standard Design K style (2 px border, violet focus, cyan edit).
     *
     * @param roller Roller widget to style.
     */
    void styleStandardRoller(lv_obj_t *roller);

    /**
     * @brief Create the compact 3-row scrolling list that fills the page below the header.
     *
     * @param root Page, a flex column.
     * @param counterLabel Optional header label updated with `"idx/total"` as rows receive focus.
     * @return Scrolling list.
     */
    lv_obj_t *createScrollList(lv_obj_t *root, lv_obj_t *counterLabel = nullptr);

    /**
     * @brief Refresh the optional `"idx/total"` header counter for a list row.
     *
     * @param row Focused list row widget.
     */
    void updateListCounterForRow(lv_obj_t *row);

    /**
     * @brief Add a grey text between two input fields.
     *
     * @param parent Row with the fields.
     * @param text Text, for example ":".
     */
    void addSeparatorLabel(lv_obj_t *parent, const char *text);

    /**
     * @brief Create the slim `18 px` page header with a back button, title, and optional right label.
     *
     * @param root Page, a flex column.
     * @param userData Passed to @p backCb.
     * @param title Page title.
     * @param backCb Called when back is clicked.
     * @param outTitle Receives the title label if not null.
     * @param outRight Receives the optional right-aligned muted label (for `"1/N"` or summary) if not null.
     * @return Back button.
     */
    lv_obj_t *createSettingsHeader(lv_obj_t *root, void *userData, const char *title, lv_event_cb_t backCb,
                                   lv_obj_t **outTitle = nullptr, lv_obj_t **outRight = nullptr);

    /**
     * @brief Add a Design K compact row (`18 px` tall, 3 visible per screen) to a scroll list.
     *
     * @param list List from `createScrollList`.
     * @param userData Passed to @p clickCb.
     * @param leftText Primary row label.
     * @param rightText Optional right-aligned value or chevron (may be nullptr or empty).
     * @param clickCb Optional click callback (may be nullptr for non-interactive rows).
     * @param outRightLabel Receives the right label if not null.
     * @param mutedKey True for read-only key/value rows (muted left key, white right value).
     * @param danger True for alert/destructive rows (red label and red focus outline).
     * @return The created row button.
     */
    lv_obj_t *addSettingsRow(lv_obj_t *list, void *userData, const char *leftText, const char *rightText,
                             lv_event_cb_t clickCb, lv_obj_t **outRightLabel = nullptr, bool mutedKey = false,
                             bool danger = false);

    /**
     * @brief Create a positioned Design K action button with centered label.
     *
     * @param parent Parent container.
     * @param text Button label text.
     * @param danger True for red destructive/stop styling.
     * @param x X position in pixels.
     * @param y Y position in pixels.
     * @param w Width in pixels.
     * @param h Height in pixels.
     * @param clickCb Click callback.
     * @param userData Passed to @p clickCb.
     * @return Created button widget.
     */
    lv_obj_t *createActionBtn(lv_obj_t *parent, const char *text, bool danger, int32_t x, int32_t y, int32_t w,
                              int32_t h, lv_event_cb_t clickCb, void *userData);

    /**
     * @brief Configuration for a Design K click-to-confirm OK/Cancel dialog (`284 x 76 px`).
     */
    struct ConfirmDialogConfig
    {
        const char *title{nullptr};
        const char *body{nullptr};
        const char *hint{nullptr};
        const char *confirmText{"OK"};
        const char *cancelText{"Back"};
        lv_color_t titleColor{};
        lv_color_t hintColor{};
        bool useCustomTitleColor{false};
        bool useCustomHintColor{false};
        bool confirmDanger{false};
        bool focusConfirm{true};
        bool preserveFocus{false};
    };

    /**
     * @brief Action buttons created by `buildConfirmDialog()`.
     */
    struct ConfirmDialogButtons
    {
        lv_obj_t *confirmBtn{nullptr};
        lv_obj_t *cancelBtn{nullptr};
    };

    /**
     * @brief Build a standard Design K click-to-confirm dialog inside @p parent.
     *
     * @details If @p parent is a top-level LVGL screen, wraps it in a full-screen black
     * `createPageRoot(parent)` container automatically so the background is never grey.
     *
     * @param parent Screen or page root container.
     * @param config Dialog text, colors, and focus options.
     * @param onConfirm Click callback for the top confirm button.
     * @param onCancel Click callback for the bottom cancel/back button.
     * @param userData User data passed to both callbacks.
     * @return Pointers to the created confirm and cancel buttons.
     */
    ConfirmDialogButtons buildConfirmDialog(lv_obj_t *parent, const ConfirmDialogConfig &config,
                                            lv_event_cb_t onConfirm, lv_event_cb_t onCancel, void *userData);

    /**
     * @brief Resolve the active maximum basal rate limit in 0.01 U/h units (clamped to hard safety bounds).
     *
     * @param state Current HMI state snapshot.
     * @return Maximum basal rate in centi-U/h (>= 1).
     */
    int32_t resolveMaxBasalRateCentiUph(const HmiState &state);
} // namespace hmi_ui

#endif // HMI_UI_SETTINGS_WIDGETS_H
