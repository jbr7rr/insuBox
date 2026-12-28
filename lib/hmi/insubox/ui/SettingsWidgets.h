#ifndef HMI_UI_SETTINGS_WIDGETS_H
#define HMI_UI_SETTINGS_WIDGETS_H

#include <cstdint>
#include <lvgl.h>

/// Parts shared by the settings pages.
namespace hmi_ui
{
    /**
     * @brief Give a spinbox the compact settings style.
     *
     * @param spinbox Spinbox to style.
     * @param widthPx Width in pixels.
     */
    void styleCompactSpinbox(lv_obj_t *spinbox, int32_t widthPx);

    /**
     * @brief Create the list that fills the page below the header.
     *
     * @param root Page, a flex column.
     * @return Scrolling list.
     */
    lv_obj_t *createScrollList(lv_obj_t *root);

    /**
     * @brief Add a grey text between two input fields.
     *
     * @param parent Row with the fields.
     * @param text Text, for example ":".
     */
    void addSeparatorLabel(lv_obj_t *parent, const char *text);

    /**
     * @brief Create the header with a back button.
     *
     * @param root Page, a flex column.
     * @param userData Passed to @p backCb.
     * @param title Page title.
     * @param backCb Called when back is clicked.
     * @param outTitle Receives the title label if not null.
     * @return Back button.
     */
    lv_obj_t *createSettingsHeader(lv_obj_t *root, void *userData, const char *title, lv_event_cb_t backCb,
                                   lv_obj_t **outTitle = nullptr);

    /**
     * @brief Add a row that can be clicked.
     *
     * @param list List from `createScrollList`.
     * @param userData Passed to @p clickCb.
     * @param leftText Name.
     * @param rightText Current value.
     * @param clickCb Called when the row is clicked.
     * @param outRightLabel Receives the value label if not null.
     * @return The row.
     */
    lv_obj_t *addSettingsRow(lv_obj_t *list, void *userData, const char *leftText, const char *rightText,
                             lv_event_cb_t clickCb, lv_obj_t **outRightLabel = nullptr);
} // namespace hmi_ui

#endif // HMI_UI_SETTINGS_WIDGETS_H
