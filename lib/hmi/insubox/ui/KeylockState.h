#ifndef HMI_UI_KEYLOCK_STATE_H
#define HMI_UI_KEYLOCK_STATE_H

#include <cstdint>
#include <lvgl.h>

namespace hmi_ui
{
    /**
     * @brief Keypad lock state machine requiring `Up -> Down -> Enter` to unlock.
     *
     * @details Starts unlocked at boot and locks when the display sleeps. While locked, all raw input samples
     * are consumed before LVGL sees them so accidental pocket or bag presses cannot trigger menus, therapy
     * changes, bolus stops, or alarm acknowledgements.
     */
    class KeylockState
    {
    public:
        static constexpr uint32_t LOCKED_WAKE_TIMEOUT_MS = 8000U;
        static constexpr uint8_t UNLOCK_STEP_COUNT = 3U;

        /**
         * @brief Lock the keypad and reset unlock sequence progress.
         */
        void lock()
        {
            mLocked = true;
            mStep = 0U;
            mKeyDown = false;
        }

        /**
         * @brief Unlock the keypad and clear sequence progress.
         */
        void unlock()
        {
            mLocked = false;
            mStep = 0U;
            mKeyDown = false;
        }

        /**
         * @brief Return whether the keypad is currently locked.
         *
         * @return True when locked, false when unlocked.
         */
        bool isLocked() const
        {
            return mLocked;
        }

        /**
         * @brief Return the current unlock step progress (`0`..`2`).
         *
         * @return Number of completed unlock steps.
         */
        uint8_t step() const
        {
            return mStep;
        }

        /**
         * @brief Filter a raw input sample when locked and advance or reset the `Up -> Down -> Enter` sequence.
         *
         * @param data Input sample populated by the keypad driver (consumed in place while locked).
         * @param justUnlocked Set to true on the press that completes the unlock sequence.
         * @param stepChanged Set to true whenever sequence progress changes or the keypad unlocks.
         * @return True if the input sample was consumed (keypad was locked), false if passed through.
         */
        bool filter(lv_indev_data_t &data, bool &justUnlocked, bool &stepChanged)
        {
            justUnlocked = false;
            stepChanged = false;
            if (!mLocked)
            {
                return false;
            }

            const bool pressed = (data.state == LV_INDEV_STATE_PRESSED);
            uint32_t edgeKey = 0U;
            if (pressed)
            {
                if (!mKeyDown)
                {
                    mKeyDown = true;
                    edgeKey = data.key;
                }
            }
            else
            {
                mKeyDown = false;
                if (data.enc_diff < 0)
                {
                    edgeKey = LV_KEY_LEFT;
                }
                else if (data.enc_diff > 0)
                {
                    edgeKey = LV_KEY_RIGHT;
                }
            }

            consume(data);
            if (edgeKey != 0U)
            {
                advanceSequence(edgeKey, justUnlocked, stepChanged);
            }
            return true;
        }

    private:
        void advanceSequence(uint32_t key, bool &justUnlocked, bool &stepChanged)
        {
            const uint8_t prevStep = mStep;
            if (mStep == 0U && key == LV_KEY_LEFT)
            {
                mStep = 1U;
            }
            else if (mStep == 1U && key == LV_KEY_RIGHT)
            {
                mStep = 2U;
            }
            else if (mStep == 2U && key == LV_KEY_ENTER)
            {
                unlock();
                justUnlocked = true;
                stepChanged = true;
                return;
            }
            else
            {
                mStep = 0U;
            }
            stepChanged = (mStep != prevStep);
        }

        static void consume(lv_indev_data_t &data)
        {
            data.state = LV_INDEV_STATE_RELEASED;
            data.key = 0U;
            data.enc_diff = 0;
        }

        bool mLocked{false};
        uint8_t mStep{0U};
        bool mKeyDown{false};
    };
} // namespace hmi_ui

#endif // HMI_UI_KEYLOCK_STATE_H
