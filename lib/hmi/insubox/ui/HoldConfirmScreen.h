#ifndef HMI_UI_HOLD_CONFIRM_SCREEN_H
#define HMI_UI_HOLD_CONFIRM_SCREEN_H

#include <cstdint>
#include <lvgl.h>

namespace hmi_ui
{
    /**
     * @brief Visual tone for a hold-to-confirm action.
     */
    enum class HoldConfirmTone : uint8_t
    {
        NORMAL = 0U, ///< Violet accent (e.g., Bolus confirmation).
        WARNING,     ///< Amber accent (e.g., Prime with disconnect warning).
        DANGER       ///< Red accent (e.g., Reset Storage Fault).
    };

    /**
     * @brief Configuration for `HoldConfirmScreen`.
     */
    struct HoldConfirmConfig
    {
        const char *title{"Confirm"};
        const char *subtitle{"Hold ENTER 1.5s"};
        HoldConfirmTone tone{HoldConfirmTone::NORMAL};
        uint32_t holdDurationMs{1500U};
    };

    /**
     * @brief Callbacks invoked by `HoldConfirmScreen`.
     */
    struct HoldConfirmCallbacks
    {
        void *userData{nullptr};
        void (*onConfirmed)(void *userData){nullptr};
        void (*onCancel)(void *userData){nullptr};
        /**
         * @brief Optional input-boundary check verifying ENTER is still continuously held.
         *
         * @details When set, `HoldConfirmScreen` cancels the hold immediately if this returns false
         * (e.g. when another key interrupts an ENTER hold and LVGL does not emit `LV_EVENT_RELEASED`).
         */
        bool (*isEnterStillHeld)(void *userData){nullptr};
    };

    /**
     * @brief Reusable 1.5 s `ENTER` hold-to-confirm screen with live fill bar (`284 x 76 px`).
     */
    class HoldConfirmScreen
    {
    public:
        static constexpr uint32_t DEFAULT_HOLD_DURATION_MS = 1500U;

        /**
         * @brief Build the hold-to-confirm screen inside @p parent.
         *
         * @param parent Active LVGL screen object.
         * @param config Screen title, warning subtitle, accent tone, and hold duration.
         * @param callbacks Confirmed and cancel callbacks.
         */
        void create(lv_obj_t *parent, const HoldConfirmConfig &config, const HoldConfirmCallbacks &callbacks);

        /**
         * @brief Stop any active hold timer and clear widget pointers.
         */
        void reset();

        /**
         * @brief Explicitly cancel an in-progress hold and reset progress to 0% (e.g. on modal takeover).
         */
        void cancelHold();

        /**
         * @brief Return whether a hold gesture is currently in progress.
         *
         * @return True while holding ENTER before confirmation, false otherwise.
         */
        bool isHolding() const
        {
            return mHolding;
        }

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
         * @brief Return the current hold progress percentage (`0..100`).
         *
         * @return Hold bar value in percent.
         */
        int32_t progressPercent() const;

        /**
         * @brief Set progress bar value directly for deterministic visual snapshots.
         *
         * @param percent Percentage (`0..100`).
         */
        void setPreviewProgress(int32_t percent);

        /**
         * @brief Return the Hold button widget (for tests).
         *
         * @return Hold button pointer or nullptr.
         */
        lv_obj_t *holdButton() const
        {
            return mHoldBtn;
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

    private:
        lv_obj_t *mRoot{nullptr};
        lv_obj_t *mProgressBar{nullptr};
        lv_obj_t *mHoldBtn{nullptr};
        lv_obj_t *mCancelBtn{nullptr};
        lv_timer_t *mHoldTimer{nullptr};

        uint32_t mHoldDurationMs{DEFAULT_HOLD_DURATION_MS};
        uint32_t mHoldStartTick{0U};
        bool mHolding{false};
        bool mConfirmed{false};
        HoldConfirmCallbacks mCallbacks{};

        void startHold();
        void tickHold();
        void deleteTimer();
        static lv_color_t toneColor(HoldConfirmTone tone);
    };
} // namespace hmi_ui

#endif // HMI_UI_HOLD_CONFIRM_SCREEN_H
