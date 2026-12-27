#ifndef HMI_UI_ALARM_OVERLAY_H
#define HMI_UI_ALARM_OVERLAY_H

#include <cstdint>
#include <hmi/AlarmPolicy.h>
#include <lvgl.h>

namespace hmi_ui
{
    /**
     * @brief Content rendered inside `AlarmOverlay`.
     */
    struct AlarmOverlayContent
    {
        AlarmSeverity severity{AlarmSeverity::WARNING};
        const char *title{"Pump Alert"};
        const char *detail{"Check pump status"};
        const char *badge{nullptr}; ///< Optional short badge (e.g. "1/3" or "STOPPED").
        const char *buttonText{"Ack"};
        const char *secondaryButtonText{nullptr}; ///< Optional second button (e.g. "Cancel") for confirm dialogs.
    };

    /**
     * @brief Callbacks invoked when the user dismisses or acknowledges `AlarmOverlay`.
     */
    struct AlarmOverlayCallbacks
    {
        void *userData{nullptr};
        void (*onDismiss)(void *userData){nullptr};
        void (*onSecondary)(void *userData){nullptr};
    };

    /**
     * @brief Full-width `284 x 76 px` modal overlay for priority alarms, safety rejections, and partial-cancel
     * summaries.
     */
    class AlarmOverlay
    {
    public:
        /**
         * @brief Display or replace the modal overlay on @p parent.
         *
         * @param parent Active LVGL screen object.
         * @param inputDevice Encoder input device whose focus group is temporarily captured (may be nullptr in tests).
         * @param content Severity, title, detail, optional badge, and action button label.
         * @param callbacks Dismiss/acknowledge callback.
         */
        void show(lv_obj_t *parent, lv_indev_t *inputDevice, const AlarmOverlayContent &content,
                  const AlarmOverlayCallbacks &callbacks);

        /**
         * @brief Close the overlay if open and restore the default input group.
         */
        void close();

        /**
         * @brief Return whether the overlay is currently visible.
         *
         * @return True if open, false otherwise.
         */
        bool isOpen() const
        {
            return mRoot != nullptr;
        }

        /**
         * @brief Return the action (Ack/OK) button widget (for tests).
         *
         * @return Button pointer or nullptr.
         */
        lv_obj_t *actionButton() const
        {
            return mActionBtn;
        }

        /**
         * @brief Return the secondary (Cancel) button widget when present (for tests).
         *
         * @return Secondary button pointer or nullptr.
         */
        lv_obj_t *secondaryButton() const
        {
            return mSecondaryBtn;
        }

    private:
        lv_obj_t *mRoot{nullptr};
        lv_obj_t *mActionBtn{nullptr};
        lv_obj_t *mSecondaryBtn{nullptr};
        lv_group_t *mOverlayGroup{nullptr};
        lv_indev_t *mInputDevice{nullptr};
        AlarmOverlayCallbacks mCallbacks{};

        void detachGroup();
        static lv_color_t severityColor(AlarmSeverity severity);
        static const char *severityGlyph(AlarmSeverity severity);
    };
} // namespace hmi_ui

#endif // HMI_UI_ALARM_OVERLAY_H
