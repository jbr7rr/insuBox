#ifndef HMI_UI_KEYLOCK_OVERLAY_H
#define HMI_UI_KEYLOCK_OVERLAY_H

#include <array>
#include <cstdint>
#include <lvgl.h>

namespace hmi_ui
{
    /**
     * @brief Compact overlay covering the right-hand action column while the keypad is locked.
     *
     * @details Displays a padlock icon, `LOCK` label, and the 3-step `Up -> Down -> OK` unlock indicator
     * without obscuring telemetry on `MainScreen` or alert details on `AlarmOverlay`.
     */
    class KeylockOverlay
    {
    public:
        /**
         * @brief Placement geometry matching the active underlying screen's action button zone.
         */
        enum class Placement : uint8_t
        {
            MAIN_BOTTOM = 0U, ///< Covers MainScreen's bottom-right Bolus/Menu row (`124 x 23 px`).
            RIGHT_COLUMN      ///< Covers AlarmOverlay's right-hand Ack/Cancel column (`70 x 64 px`).
        };

        /**
         * @brief Show the lock overlay on @p parent (creating or recreating if placement changed) and bring it to
         * the foreground.
         *
         * @param parent Active LVGL screen object.
         * @param step Current unlock sequence progress (`0`..`2`).
         * @param placement Button-zone placement matching the active screen.
         */
        void show(lv_obj_t *parent, uint8_t step, Placement placement = Placement::MAIN_BOTTOM);

        /**
         * @brief Update the highlighted unlock step (`0`..`2`).
         *
         * @param step Current unlock sequence progress.
         */
        void setStep(uint8_t step);

        /**
         * @brief Close and delete the overlay if open.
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

    private:
        static constexpr uint8_t STEP_COUNT = 3U;

        static void drawPadlock(lv_event_t *event);
        void createWidgets(lv_obj_t *parent, Placement placement);

        lv_obj_t *mRoot{nullptr};
        Placement mPlacement{Placement::MAIN_BOTTOM};
        std::array<lv_obj_t *, STEP_COUNT> mStepPills{};
        std::array<lv_obj_t *, STEP_COUNT> mStepLabels{};
    };
} // namespace hmi_ui

#endif // HMI_UI_KEYLOCK_OVERLAY_H
