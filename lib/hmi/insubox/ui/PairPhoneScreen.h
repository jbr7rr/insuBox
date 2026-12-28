#ifndef HMI_UI_PAIR_PHONE_SCREEN_H
#define HMI_UI_PAIR_PHONE_SCREEN_H

#include <ble/BtPairingState.h>
#include <cstdint>
#include <lvgl.h>

namespace hmi_ui
{
    /**
     * @brief Callbacks invoked by `PairPhoneScreen`.
     */
    struct PairPhoneCallbacks
    {
        void *userData{nullptr};
        void (*onBack)(void *userData){nullptr};
        /** The user compared the passkey: @p accept is true if it matches the phone. */
        void (*onPasskeyAnswer)(void *userData, bool accept){nullptr};
    };

    /**
     * @brief "Pair phone" page: countdown of the pairing window, passkey check and result (`284 x 76 px`).
     *
     * The passkey check is part of this page instead of a separate pop-up, so an alarm overlay always
     * covers it and keeps the buttons, whichever comes first.
     */
    class PairPhoneScreen
    {
    public:
        /**
         * @brief Build the page inside @p parent.
         *
         * @param parent Active LVGL screen object.
         * @param callbacks Back and passkey callbacks, both required.
         */
        void create(lv_obj_t *parent, const PairPhoneCallbacks &callbacks);

        /**
         * @brief Stop the countdown and clear widget pointers. The widgets are deleted with their parent.
         */
        void reset();

        /**
         * @brief Show a new pairing state.
         *
         * @param state Latest pairing state.
         * @param remainingSec Seconds until the window closes.
         * @param hasBondedPhone True if a phone is paired already; only used when the window opens.
         */
        void update(BtPairingState state, uint32_t remainingSec, bool hasBondedPhone);

        /**
         * @brief Ask the user to compare the passkey. "Reject" is focused, so a stray press cannot accept.
         *
         * @param passkey Passkey to show, at most 999999.
         * @return True if shown, false if the page is not created or the passkey is invalid.
         */
        bool showPasskey(uint32_t passkey);

        /**
         * @brief Remove the passkey check and return to the countdown. Does nothing if it is not shown.
         */
        void hidePasskey();

        /**
         * @brief Return whether the user is being asked to compare a passkey.
         *
         * @return True while the passkey is shown.
         */
        bool isPasskeyShown() const
        {
            return mPasskeyView != nullptr;
        }

        /**
         * @brief Return whether the page widgets are currently instantiated.
         *
         * @return True if created, false otherwise.
         */
        bool isCreated() const
        {
            return mRoot != nullptr;
        }

        /**
         * @brief Return the status currently shown (for tests).
         *
         * @return Status text, or an empty string if the page is not created.
         */
        const char *statusText() const;

        /**
         * @brief Return the countdown currently shown (for tests).
         *
         * @return Remaining time, or an empty string if the window is not open.
         */
        const char *countdownText() const;

    private:
        static constexpr uint32_t REFRESH_MS = 500U;

        lv_obj_t *mRoot{nullptr};
        lv_obj_t *mStatusView{nullptr};
        lv_obj_t *mBackBtn{nullptr};
        lv_obj_t *mStatusLabel{nullptr};
        lv_obj_t *mDetailLabel{nullptr};
        lv_obj_t *mCountdownLabel{nullptr};
        lv_obj_t *mPasskeyView{nullptr};
        lv_timer_t *mTimer{nullptr};
        PairPhoneCallbacks mCallbacks{};

        BtPairingState mState{BtPairingState::CLOSED};
        bool mReplacesPhone{false};
        uint32_t mUpdatedTick{0U};
        uint32_t mWindowMs{0U};

        void createHeader();
        void createStatus();
        lv_obj_t *createAnswerButton(const char *text, int32_t y, lv_event_cb_t clickCb);
        void answerPasskey(bool accept);
        void refresh();
    };
} // namespace hmi_ui

#endif // HMI_UI_PAIR_PHONE_SCREEN_H
