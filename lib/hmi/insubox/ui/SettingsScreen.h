#ifndef HMI_UI_SETTINGS_SCREEN_H
#define HMI_UI_SETTINGS_SCREEN_H

#include <cstdint>
#include <ctime>
#include <hmi/HmiState.h>
#include <lvgl.h>

namespace hmi_ui
{
    /**
     * @brief Callbacks invoked by `SettingsScreen` user actions.
     */
    struct SettingsScreenCallbacks
    {
        void *userData{nullptr};
        void (*onSetDateTime)(void *userData, time_t unixTimestamp){nullptr};
        void (*onEnterUpdateMode)(void *userData){nullptr};
        void (*onSetHmiChimesMuted)(void *userData, bool muted){nullptr};
        void (*onSetDisplayTimeout)(void *userData, uint16_t timeoutSec){nullptr};
        void (*onClose)(void *userData){nullptr};
    };

    /**
     * @brief Device settings screen (`284 x 76 px`): Date & Time fallback, USB Update Mode, Chimes, Display Timeout.
     */
    class SettingsScreen
    {
    public:
        enum class ViewMode : uint8_t
        {
            MENU = 0U,
            DATE_TIME,
            USB_DFU_CONFIRM,
            USB_DFU_STATUS,
            DISPLAY_TIMEOUT
        };

        /**
         * @brief Build the settings screen inside @p parent.
         *
         * @param parent Active LVGL screen object.
         * @param state Current HMI state snapshot.
         * @param now Current UTC Unix timestamp used to seed the Date & Time editor.
         * @param callbacks User action callbacks.
         */
        void create(lv_obj_t *parent, const HmiState &state, time_t now, const SettingsScreenCallbacks &callbacks);

        /**
         * @brief Refresh live settings and USB Update Mode status in-place.
         *
         * @param state Updated HMI state snapshot.
         * @param preserveModalFocus True when a modal overlay owns input focus above this screen.
         */
        void updateState(const HmiState &state, bool preserveModalFocus = false);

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
         * @brief Return the current sub-view mode.
         *
         * @return Current `ViewMode`.
         */
        ViewMode viewMode() const
        {
            return mViewMode;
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
         * @brief Return the primary action button on the current view (for tests).
         *
         * @return Primary button pointer or nullptr.
         */
        lv_obj_t *primaryButton() const
        {
            return mPrimaryBtn;
        }

        /**
         * @brief Return the number of days in the given Gregorian calendar month.
         *
         * @param year Full 4-digit year (e.g. 2026).
         * @param month Month number (`1..12`).
         * @return Days in month (`28..31`).
         */
        static int daysInMonth(int year, int month);

        /**
         * @brief Convert UTC civil date/time components to Unix epoch seconds.
         *
         * @param year Full 4-digit year (`>= 2024`).
         * @param month Month (`1..12`).
         * @param day Day of month (`1..31`, clamped to month length).
         * @param hour Hour (`0..23`).
         * @param minute Minute (`0..59`).
         * @return UTC Unix timestamp in seconds.
         */
        static time_t civilToUnixUtc(int year, int month, int day, int hour, int minute);

    private:
        lv_obj_t *mParent{nullptr};
        lv_obj_t *mRoot{nullptr};
        lv_obj_t *mChimeValueLabel{nullptr};
        lv_obj_t *mTimeoutValueLabel{nullptr};
        lv_obj_t *mDfuStatusTitle{nullptr};
        lv_obj_t *mDfuStatusDetail{nullptr};
        lv_obj_t *mDfuRetryBtn{nullptr};
        lv_obj_t *mYearSpin{nullptr};
        lv_obj_t *mMonthSpin{nullptr};
        lv_obj_t *mDaySpin{nullptr};
        lv_obj_t *mHourSpin{nullptr};
        lv_obj_t *mMinSpin{nullptr};
        lv_obj_t *mPrimaryBtn{nullptr};

        HmiState mState{};
        SettingsScreenCallbacks mCallbacks{};
        ViewMode mViewMode{ViewMode::MENU};
        bool mPreserveModalFocus{false};
        uint32_t mDfuRequestSeq{0U};

        int mDraftYear{2026};
        int mDraftMonth{1};
        int mDraftDay{1};
        int mDraftHour{12};
        int mDraftMinute{0};

        void seedDateTime(time_t now);
        void rebuildView();
        void buildMenuView();
        void buildDateTimeView();
        void buildUsbDfuConfirmView();
        void buildUsbDfuStatusView();
        void buildDisplayTimeoutView();
        void refreshMenuLabels();
        void refreshDfuStatusLabels();
        void clampDaySpinbox();
        lv_obj_t *createHeader(const char *title, lv_event_cb_t backCb);
        lv_obj_t *addRow(lv_obj_t *list, const char *leftText, const char *rightText, lv_event_cb_t clickCb,
                         lv_obj_t **outRightLabel = nullptr);
    };
} // namespace hmi_ui

#endif // HMI_UI_SETTINGS_SCREEN_H
