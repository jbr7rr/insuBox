#ifndef HMI_UI_BOLUS_SCREEN_H
#define HMI_UI_BOLUS_SCREEN_H

#include <cstdint>
#include <hmi/HmiState.h>
#include <lvgl.h>

namespace hmi_ui
{
    /**
     * @brief Callbacks invoked by `BolusScreen` user actions.
     */
    struct BolusScreenCallbacks
    {
        void *userData{nullptr};
        void (*onNext)(void *userData, float amountUnits){nullptr};
        void (*onCancel)(void *userData){nullptr};
    };

    /**
     * @brief Safety-capped bolus dose entry screen (`284 x 76 px`, 0.05 U step, no rollover).
     */
    class BolusScreen
    {
    public:
        static constexpr float DEFAULT_MAX_SINGLE_BOLUS = 15.0f; ///< Fallback when pump snapshot not yet received.

        /**
         * @brief Build the bolus entry screen inside @p parent.
         *
         * @param parent Active LVGL screen object.
         * @param state Current HMI state supplying safety limits and 1h delivered context.
         * @param callbacks User action callbacks.
         */
        void create(lv_obj_t *parent, const HmiState &state, const BolusScreenCallbacks &callbacks);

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
         * @brief Return the currently selected bolus amount in insulin units.
         *
         * @return Selected bolus in Units (0.00 .. maxSingleBolusUnits).
         */
        float getValueUnits() const;

        /**
         * @brief Programmatically set the selected bolus amount (clamped to valid range).
         *
         * @param units Desired bolus in Units.
         */
        void setValueUnits(float units);

        /**
         * @brief Return the active maximum single bolus ceiling in Units.
         *
         * @return Maximum selectable bolus in Units.
         */
        float maxUnits() const
        {
            return static_cast<float>(mMaxCentiUnits) / 100.0f;
        }

        /**
         * @brief Return the underlying LVGL spinbox widget (for tests).
         *
         * @return Spinbox widget pointer or nullptr.
         */
        lv_obj_t *spinbox() const
        {
            return mSpinbox;
        }

        /**
         * @brief Return the Next button widget (for tests).
         *
         * @return Next button pointer or nullptr.
         */
        lv_obj_t *nextButton() const
        {
            return mNextBtn;
        }

        /**
         * @brief Return the Cancel button widget (for tests).
         *
         * @return Cancel button pointer or nullptr.
         */
        lv_obj_t *cancelButton() const
        {
            return mCancelBtn;
        }

        /**
         * @brief Return whether the near-limit warning label below the entry is currently visible.
         *
         * @return True when approaching or exceeding single-bolus or hourly caps.
         */
        bool isLimitWarningVisible() const;

    private:
        lv_obj_t *mRoot{nullptr};
        lv_obj_t *mSpinbox{nullptr};
        lv_obj_t *mLimitLabel{nullptr};
        lv_obj_t *mNextBtn{nullptr};
        lv_obj_t *mCancelBtn{nullptr};
        int32_t mMaxCentiUnits{1500};
        float mDeliveredLastHour{0.0f};
        float mMaxHourlyUnits{20.0f};
        BolusScreenCallbacks mCallbacks{};

        void updateLimitWarning();
        static int32_t resolveMaxCentiUnits(const HmiState &state);
    };
} // namespace hmi_ui

#endif // HMI_UI_BOLUS_SCREEN_H
