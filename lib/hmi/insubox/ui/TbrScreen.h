#ifndef HMI_UI_TBR_SCREEN_H
#define HMI_UI_TBR_SCREEN_H

#include <cstdint>
#include <ctime>
#include <hmi/HmiState.h>
#include <lvgl.h>

namespace hmi_ui
{
    /**
     * @brief Callbacks invoked by `TbrScreen` user actions.
     */
    struct TbrScreenCallbacks
    {
        void *userData{nullptr};
        void (*onStartTbr)(void *userData, float rateUph, uint16_t durationMinutes){nullptr};
        void (*onCancelTbr)(void *userData){nullptr};
        void (*onClose)(void *userData){nullptr};
    };

    /**
     * @brief Temporary Basal Rate (TBR) management and editor screen (`284 x 76 px`).
     *
     * @details Displays active TBR status with click-to-confirm Cancel and Replace actions when a TBR is
     * running, or a rate + duration editor (`15m`..`24h` in `15m` steps) with click-to-confirm Start.
     */
    class TbrScreen
    {
    public:
        enum class ViewMode : uint8_t
        {
            ACTIVE = 0U,
            EDIT,
            CONFIRM_START,
            CONFIRM_CANCEL
        };

        static constexpr uint16_t DURATION_STEP_MIN = 15U;
        static constexpr uint16_t MIN_DURATION_MIN = 15U;
        static constexpr uint16_t MAX_DURATION_MIN = TempBasalRate::MAX_DURATION_MINUTES;
        static constexpr uint16_t DEFAULT_DURATION_MIN = 60U;
        static constexpr float DEFAULT_MAX_BASAL_RATE_UPH = 5.0f;

        /**
         * @brief Build the TBR screen inside @p parent.
         *
         * @param parent Active LVGL screen object.
         * @param state Current HMI state supplying active TBR, scheduled basal, and safety limits.
         * @param now Current Unix timestamp used to compute remaining active TBR time.
         * @param callbacks User action callbacks.
         */
        void create(lv_obj_t *parent, const HmiState &state, time_t now, const TbrScreenCallbacks &callbacks);

        /**
         * @brief Refresh active TBR display state in-place if currently showing the ACTIVE view.
         *
         * @param state Updated HMI state.
         * @param now Current Unix timestamp.
         * @param preserveModalFocus True when a modal overlay owns input focus above this screen.
         */
        void updateState(const HmiState &state, time_t now, bool preserveModalFocus = false);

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
         * @brief Return the currently selected TBR rate in U/h.
         *
         * @return Selected rate in U/h (`0.00` .. `maxRateUph()`).
         */
        float selectedRateUph() const;

        /**
         * @brief Programmatically set the TBR rate in U/h (clamped to valid range).
         *
         * @param rateUph Desired rate in U/h.
         */
        void setSelectedRateUph(float rateUph);

        /**
         * @brief Return the currently selected TBR duration in minutes (`15..1440`).
         *
         * @return Selected duration in minutes.
         */
        uint16_t selectedDurationMinutes() const;

        /**
         * @brief Programmatically set the TBR duration in minutes (snapped/clamped to 15m steps).
         *
         * @param minutes Desired duration in minutes.
         */
        void setSelectedDurationMinutes(uint16_t minutes);

        /**
         * @brief Return the active maximum basal rate ceiling in U/h.
         *
         * @return Maximum selectable TBR rate in U/h.
         */
        float maxRateUph() const
        {
            return static_cast<float>(mMaxRateCentiUph) / 100.0f;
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
         * @brief Return the rate spinbox widget when in EDIT mode (for tests).
         *
         * @return Spinbox pointer or nullptr.
         */
        lv_obj_t *rateSpinbox() const
        {
            return mRateSpinbox;
        }

        /**
         * @brief Return the duration roller widget when in EDIT mode (for tests).
         *
         * @return Roller pointer or nullptr.
         */
        lv_obj_t *durationRoller() const
        {
            return mDurationRoller;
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
         * @brief Return the secondary action button on the current view (for tests).
         *
         * @return Secondary button pointer or nullptr.
         */
        lv_obj_t *secondaryButton() const
        {
            return mSecondaryBtn;
        }

    private:
        lv_obj_t *mParent{nullptr};
        lv_obj_t *mRoot{nullptr};
        lv_obj_t *mActiveRateLabel{nullptr};
        lv_obj_t *mActiveRemLabel{nullptr};
        lv_obj_t *mRateSpinbox{nullptr};
        lv_obj_t *mDurationRoller{nullptr};
        lv_obj_t *mFooterLabel{nullptr};
        lv_obj_t *mPrimaryBtn{nullptr};
        lv_obj_t *mSecondaryBtn{nullptr};

        struct ViewState
        {
            bool hasPumpState{false};
            TempBasalRate activeTbr{};
            float scheduledBasalRateUph{0.0f};
        };

        ViewState mState{};
        time_t mNow{0};
        TbrScreenCallbacks mCallbacks{};
        ViewMode mViewMode{ViewMode::EDIT};
        bool mReplacingActive{false};
        bool mPreserveModalFocus{false};
        int32_t mMaxRateCentiUph{500};
        int32_t mDraftRateCentiUph{0};
        uint16_t mDraftDurationMin{DEFAULT_DURATION_MIN};

        void rebuildView();
        void buildActiveView();
        void updateActiveLabels();
        void buildEditView();
        void buildConfirmStartView();
        void buildConfirmCancelView();
        void updateEditFooter();
        void applyState(const HmiState &state);

        static const char *durationRollerOptions();
        static void formatDuration(uint16_t minutes, char *buf, size_t size);
    };
} // namespace hmi_ui

#endif // HMI_UI_TBR_SCREEN_H
