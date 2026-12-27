#ifndef HMI_UI_STATUS_SCREEN_H
#define HMI_UI_STATUS_SCREEN_H

#include <hmi/HmiState.h>
#include <lvgl.h>

namespace hmi_ui
{
    /**
     * @brief Callbacks invoked by `StatusScreen` user actions.
     */
    struct StatusScreenCallbacks
    {
        void *userData{nullptr};
        void (*onClose)(void *userData){nullptr};
    };

    /**
     * @brief Read-only pump status and therapy summary screen (`284 x 76 px`).
     *
     * @details Displays 1h delivered vs. hourly cap, Total Daily Basal, reservoir level,
     * battery state (SoC and mV), active patient safety profile, and firmware version.
     */
    class StatusScreen
    {
    public:
        /**
         * @brief Build the status screen inside @p parent.
         *
         * @param parent Active LVGL screen object.
         * @param state Current HMI state snapshot.
         * @param callbacks User action callbacks.
         */
        void create(lv_obj_t *parent, const HmiState &state, const StatusScreenCallbacks &callbacks);

        /**
         * @brief Refresh status values in-place without rebuilding widgets or resetting focus.
         *
         * @param state Updated HMI state snapshot.
         */
        void update(const HmiState &state);

        /**
         * @brief Clear internal widget pointers before the parent screen is cleaned.
         */
        void reset();

        /**
         * @brief Return whether the screen widgets are currently instantiated.
         *
         * @return True if created, false otherwise.
         */
        bool isCreated() const
        {
            return mRoot != nullptr;
        }

        /**
         * @brief Return the root container widget (for tests).
         *
         * @return Root object pointer or nullptr.
         */
        lv_obj_t *root() const
        {
            return mRoot;
        }

        /**
         * @brief Return the firmware version string shown on this screen.
         *
         * @return Static firmware version string.
         */
        static const char *firmwareVersionString();

    private:
        lv_obj_t *mRoot{nullptr};
        lv_obj_t *mHourlyValue{nullptr};
        lv_obj_t *mTdbValue{nullptr};
        lv_obj_t *mReservoirValue{nullptr};
        lv_obj_t *mBatteryValue{nullptr};
        lv_obj_t *mProfileValue{nullptr};
        lv_obj_t *mFwValue{nullptr};
        StatusScreenCallbacks mCallbacks{};

        lv_obj_t *addInfoRow(lv_obj_t *list, const char *labelText, lv_obj_t **outValueLabel);
        static float computeTotalDailyBasal(const BasalProfile &profile);
    };
} // namespace hmi_ui

#endif // HMI_UI_STATUS_SCREEN_H
