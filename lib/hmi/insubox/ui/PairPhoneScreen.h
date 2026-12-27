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
    };

    /**
     * @brief "Pair phone" page: countdown of the pairing window and result (`284 x 76 px`).
     */
    class PairPhoneScreen
    {
    public:
        /**
         * @brief Build the page inside @p parent.
         *
         * @param parent Active LVGL screen object.
         * @param callbacks Back callback.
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
         * @brief Return whether the page widgets are currently instantiated.
         *
         * @return True if created, false otherwise.
         */
        bool isCreated() const
        {
            return mRoot != nullptr;
        }

        /**
         * @brief Return the text currently shown (for tests).
         *
         * @return Status text, or an empty string if the page is not created.
         */
        const char *statusText() const;

    private:
        static constexpr uint32_t REFRESH_MS = 500U;

        lv_obj_t *mRoot{nullptr};
        lv_obj_t *mStatusLabel{nullptr};
        lv_timer_t *mTimer{nullptr};
        PairPhoneCallbacks mCallbacks{};

        BtPairingState mState{BtPairingState::CLOSED};
        bool mReplacesPhone{false};
        uint32_t mUpdatedTick{0U};
        uint32_t mWindowMs{0U};

        void refresh();
    };
} // namespace hmi_ui

#endif // HMI_UI_PAIR_PHONE_SCREEN_H
