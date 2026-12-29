#ifndef HMI_UI_TIME_SCREEN_H
#define HMI_UI_TIME_SCREEN_H

#include <cstdint>
#include <ctime>
#include <hmi/HmiState.h>
#include <lvgl.h>
#include <optional>
#include <utils/TimeZonePlaces.h>

namespace hmi_ui
{
    /**
     * @brief Callbacks invoked by `TimeScreen` user actions.
     */
    struct TimeScreenCallbacks
    {
        void *userData{nullptr};
        void (*onSetDateTime)(void *userData, time_t utc){nullptr};
        void (*onSetTimeZone)(void *userData, const TimeZoneSetting &setting){nullptr};
        void (*onSetConfirmPhoneZone)(void *userData, bool confirm){nullptr};
        void (*onClose)(void *userData){nullptr};
    };

    /**
     * @brief Pages to set the local time and the time zone (`284 x 76 px`).
     */
    class TimeScreen
    {
    public:
        enum class ViewMode : uint8_t
        {
            MENU = 0U,
            REGION,
            PLACE,
            OFFSET, ///< Offset set by hand, for places that are not in the list
            DATE_TIME,
            WHICH_HOUR, ///< The time exists twice because daylight saving time ends
            PHONE_ZONE  ///< Choose what the phone's new time zone is called
        };

        /**
         * @brief Build the pages inside @p parent.
         *
         * @param parent Active LVGL screen object.
         * @param state Current HMI state snapshot.
         * @param now Current UTC time in seconds, first value of the date and time fields.
         * @param callbacks User action callbacks.
         * @param firstView Page to start with.
         */
        void create(lv_obj_t *parent, const HmiState &state, time_t now, const TimeScreenCallbacks &callbacks,
                    ViewMode firstView = ViewMode::MENU);

        /**
         * @brief Show new values. A page that asks about a time zone never applies to another one than it shows.
         *
         * @param state Updated HMI state snapshot.
         * @param preserveModalFocus True when an overlay above this screen owns the buttons.
         */
        void updateState(const HmiState &state, bool preserveModalFocus = false);

        /**
         * @brief Forget the widgets before the parent screen is cleaned.
         */
        void reset();

        /**
         * @brief Return whether the pages are on the screen.
         *
         * @return True if created.
         */
        bool isCreated() const
        {
            return mRoot != nullptr;
        }

        /**
         * @brief Return the current page.
         *
         * @return Current `ViewMode`.
         */
        ViewMode viewMode() const
        {
            return mViewMode;
        }

        /**
         * @brief Return the title label (for tests).
         *
         * @return Label or nullptr.
         */
        lv_obj_t *titleLabel() const
        {
            return mTitle;
        }

    private:
        lv_obj_t *mParent{nullptr};
        lv_obj_t *mRoot{nullptr};
        lv_obj_t *mTitle{nullptr};
        lv_obj_t *mZoneLabel{nullptr};
        lv_obj_t *mConfirmLabel{nullptr};
        lv_obj_t *mYearSpin{nullptr};
        lv_obj_t *mMonthSpin{nullptr};
        lv_obj_t *mDaySpin{nullptr};
        lv_obj_t *mHourSpin{nullptr};
        lv_obj_t *mMinSpin{nullptr};

        struct ViewState
        {
            TimeZoneSetting timeZone{};
            std::optional<PhoneTimeZone> waitingPhoneZone{};
        };

        ViewState mState{};
        TimeScreenCallbacks mCallbacks{};
        ViewMode mViewMode{ViewMode::MENU};
        TimeZoneRegion mRegion{TimeZoneRegion::EUROPE};
        bool mPreserveModalFocus{false};
        time_t mNow{0};
        UtcMatches mMatches{};
        std::optional<PhoneTimeZone> mShownPhoneZone{}; ///< The phone's zone on the screen.
        TimeZoneSetting mShownZone{};                   ///< Time zone of the date and time on the screen.

        void applyState(const HmiState &state);
        void forgetWidgets();
        void show(ViewMode view);
        void goBack();
        void buildMenuView();
        void buildRegionView();
        void buildPlaceView();
        void buildOffsetView();
        void buildDateTimeView();
        void buildDateFields(lv_obj_t *row, const CivilTime &local);
        void buildWhichHourView();
        void buildPhoneZoneView();
        void refreshMenuLabels();
        void clampDay();
        void onDateTimeEntered();
        void onOffsetEntered();
        void setDateTime(time_t utc);
        void chooseZone(const TimeZoneSetting &setting);
        void choosePlace(size_t index);
        void focus(lv_obj_t *obj) const;
        void showProblem(const char *text) const;
        lv_obj_t *addPlaceRow(lv_obj_t *list, size_t index);
        lv_obj_t *createFieldRow();
        lv_obj_t *addField(lv_obj_t *row, int32_t min, int32_t max, uint32_t digits, int32_t value, int32_t widthPx);
        lv_obj_t *addSetButton(lv_obj_t *row, lv_event_cb_t clickCb);
    };
} // namespace hmi_ui

#endif // HMI_UI_TIME_SCREEN_H
