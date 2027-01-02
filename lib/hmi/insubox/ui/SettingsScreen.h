#ifndef HMI_UI_SETTINGS_SCREEN_H
#define HMI_UI_SETTINGS_SCREEN_H

#include <cstdint>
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
        void (*onOpenPairPhone)(void *userData){nullptr};
        void (*onSetFlightMode)(void *userData, bool enable){nullptr};
        void (*onOpenTime)(void *userData){nullptr};
        void (*onEnterUpdateMode)(void *userData){nullptr};
        void (*onSetHmiChimesMuted)(void *userData, bool muted){nullptr};
        void (*onSetDisplayTimeout)(void *userData, uint16_t timeoutSec){nullptr};
        void (*onClose)(void *userData){nullptr};
    };

    /**
     * @brief Device settings screen (`284 x 76 px`): Phone, Flight Mode, Time, Sounds, Timeout, USB Update.
     */
    class SettingsScreen
    {
    public:
        enum class ViewMode : uint8_t
        {
            MENU = 0U,
            FLIGHT_MODE_CONFIRM,
            USB_DFU_CONFIRM,
            USB_DFU_STATUS,
            DISPLAY_TIMEOUT
        };

        /**
         * @brief Build the settings screen inside @p parent.
         *
         * @param parent Active LVGL screen object.
         * @param state Current HMI state snapshot.
         * @param callbacks User action callbacks.
         */
        void create(lv_obj_t *parent, const HmiState &state, const SettingsScreenCallbacks &callbacks);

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

    private:
        lv_obj_t *mParent{nullptr};
        lv_obj_t *mRoot{nullptr};
        lv_obj_t *mPairPhoneValueLabel{nullptr};
        lv_obj_t *mFlightModeValueLabel{nullptr};
        lv_obj_t *mChimeValueLabel{nullptr};
        lv_obj_t *mTimeoutValueLabel{nullptr};
        lv_obj_t *mDfuStatusTitle{nullptr};
        lv_obj_t *mDfuStatusDetail{nullptr};
        lv_obj_t *mDfuRetryBtn{nullptr};
        lv_obj_t *mPrimaryBtn{nullptr};

        struct ViewState
        {
            bool flightMode{false};
            bool hmiChimesMuted{false};
            uint16_t displayTimeoutSec{30U};
            bool updateModeSupported{true};
            bool updateModeActive{false};
            bool updateModeRejected{false};
            uint32_t updateModeSequence{0U};
            bool dfuEligible{false};
        };

        ViewState mState{};
        SettingsScreenCallbacks mCallbacks{};
        ViewMode mViewMode{ViewMode::MENU};
        bool mPreserveModalFocus{false};
        uint32_t mDfuRequestSeq{0U};

        void applyState(const HmiState &state);
        void rebuildView();
        void buildMenuView();
        void buildFlightModeConfirmView();
        void buildUsbDfuConfirmView();
        void buildUsbDfuStatusView();
        void buildDisplayTimeoutView();
        void refreshMenuLabels();
        void refreshDfuStatusLabels();
    };
} // namespace hmi_ui

#endif // HMI_UI_SETTINGS_SCREEN_H
