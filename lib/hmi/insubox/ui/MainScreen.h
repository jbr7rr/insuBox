#ifndef HMI_UI_MAIN_SCREEN_H
#define HMI_UI_MAIN_SCREEN_H

#include <hmi/HmiState.h>
#include <lvgl.h>

namespace hmi_ui
{
    /**
     * @brief Callbacks invoked by MainScreen action buttons.
     */
    struct MainScreenCallbacks
    {
        void *userData{nullptr};
        void (*onBolus)(void *userData){nullptr};
        void (*onStop)(void *userData){nullptr};
        void (*onMenu)(void *userData){nullptr};
    };

    /**
     * @brief Main 284 x 76 px home screen showing telemetry, CGM glucose/plot (when paired), pump status, and actions.
     */
    class MainScreen
    {
    public:
        /**
         * @brief Build the main screen widgets on @p parent.
         *
         * @param parent Parent LVGL screen object.
         * @param callbacks Action button callbacks.
         */
        void create(lv_obj_t *parent, const MainScreenCallbacks &callbacks);

        /**
         * @brief Refresh all labels, colors, progress bars, plot points, and action buttons from @p state.
         *
         * @param state Current HMI view-model snapshot.
         */
        void update(const HmiState &state);

        /**
         * @brief Check whether the screen widgets are currently mounted.
         *
         * @return True if created and not destroyed, false otherwise.
         */
        bool isCreated() const
        {
            return mRoot != nullptr;
        }

        /**
         * @brief Clear internal widget pointers (call before `lv_obj_clean(screen)`).
         */
        void reset();

    private:
        void createActions();
        void createChart();
        void updateGlucose(const AidDisplayState &aid);
        void positionGlucose(const AidDisplayState &aid);
        void updateDelivery(const HmiState &state, bool paired);
        void updateTelemetry(const HmiState &state);
        void updateIob(const AidDisplayState &aid);
        void updatePower(const HmiState &state);
        void updateRate(const HmiState &state, bool paired);
        void updatePrimaryZone(const HmiState &state);
        void updateActionButtons(const HmiState &state);

        static void drawTrend(lv_event_t *event);
        static void drawInsulinIcons(lv_event_t *event);
        static void drawAutoLoop(lv_event_t *event);
        static void formatTime(const TimeZoneSetting &timeZone, time_t ts, char *buf, size_t bufSize);
        static void formatRemainingMinutes(time_t now, time_t endTs, char *buf, size_t bufSize);

        MainScreenCallbacks mCallbacks{};
        bool mPrimaryActionIsStop{false};
        bool mBlocked{false};
        int32_t mPlotMax{160};

        lv_obj_t *mRoot{nullptr};
        BgTrend mTrend{BgTrend::UNKNOWN};
        lv_obj_t *mTrendArrow{nullptr};
        lv_obj_t *mAgeLabel{nullptr};
        lv_obj_t *mBgLabel{nullptr};
        lv_obj_t *mTimeLabel{nullptr};
        lv_obj_t *mIobLabel{nullptr};
        lv_obj_t *mReservoirLabel{nullptr};
        lv_obj_t *mIconsLabel{nullptr};
        lv_obj_t *mAutoLoop{nullptr};
        lv_obj_t *mBatteryLabel{nullptr};

        lv_obj_t *mHeroLabel{nullptr};
        lv_obj_t *mSubLabel{nullptr};
        lv_obj_t *mBadgeLabel{nullptr};
        lv_obj_t *mProgressBar{nullptr};
        lv_obj_t *mBgChart{nullptr};
        lv_chart_series_t *mBgSeries{nullptr};
        lv_chart_series_t *mLowSeries{nullptr};
        lv_chart_series_t *mHighSeries{nullptr};

        lv_obj_t *mPrimaryBtn{nullptr};
        lv_obj_t *mPrimaryBtnLabel{nullptr};
        lv_obj_t *mMenuBtn{nullptr};
    };
} // namespace hmi_ui

#endif // HMI_UI_MAIN_SCREEN_H
