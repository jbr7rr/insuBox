#ifndef HMI_UI_WAKE_KEY_FILTER_H
#define HMI_UI_WAKE_KEY_FILTER_H

#include <lvgl.h>

namespace hmi_ui
{
    /**
     * @brief Intercepts keypad/encoder wake presses (Left, Right, Enter) before LVGL processes navigation or clicks.
     *
     * @details When the display is off, the first press of any key wakes the display and is consumed along with any
     * held repeats until the key is released. This prevents waking the screen with Up/Down from moving focus off
     * an active Stop button, and prevents waking with Enter from firing a click.
     */
    class WakeKeyFilter
    {
    public:
        /**
         * @brief Filter raw input device data before LVGL encoder processing.
         *
         * @param data Input sample populated by the underlying keypad driver (modified in place when swallowed).
         * @param displayOn True if the display is currently awake, false if sleeping.
         * @param shouldWake Set to true when a key press while sleeping should wake the display.
         * @return True if the input sample was consumed/swallowed, false if passed through to LVGL.
         */
        bool filter(lv_indev_data_t &data, bool displayOn, bool &shouldWake)
        {
            shouldWake = false;
            const bool pressed = (data.state == LV_INDEV_STATE_PRESSED);
            const bool hasActivity = pressed || (data.enc_diff != 0);
            mAnyKeyHeld = pressed;

            if (mSwallowUntilRelease)
            {
                mEnterHeldContinuously = false;
                if (data.state == LV_INDEV_STATE_RELEASED)
                {
                    mSwallowUntilRelease = false;
                }
                consume(data);
                return true;
            }

            if (!displayOn)
            {
                mEnterHeldContinuously = false;
                if (hasActivity)
                {
                    shouldWake = true;
                    if (pressed)
                    {
                        mSwallowUntilRelease = true;
                    }
                    consume(data);
                    return true;
                }
                return false;
            }

            // Continuous ENTER hold is true ONLY while ENTER is pressed with no other key or encoder step.
            mEnterHeldContinuously = pressed && (data.key == LV_KEY_ENTER) && (data.enc_diff == 0);
            return false;
        }

        /**
         * @brief Return whether ENTER is continuously held with no intervening key press or swallow.
         *
         * @return True only when the latest raw input sample is an unswallowed ENTER press.
         */
        bool isEnterHeldContinuously() const
        {
            return mEnterHeldContinuously;
        }

        /**
         * @brief Return whether any physical key is currently held down.
         *
         * @return True if the latest raw input sample had `LV_INDEV_STATE_PRESSED`.
         */
        bool isAnyKeyHeld() const
        {
            return mAnyKeyHeld;
        }

        /**
         * @brief Swallow all input until the currently pressed key is released.
         *
         * @details Used after a hold-to-confirm action completes or when a modal overlay takes over while a key
         * is physically held down, preventing the lingering press/release from triggering widgets on the new screen.
         */
        void swallowUntilRelease()
        {
            mSwallowUntilRelease = true;
            mEnterHeldContinuously = false;
        }

        /**
         * @brief Swap UP/DOWN direction while editing numeric widgets so physical UP increments and DOWN decrements.
         *
         * @details Keypad DTS maps physical UP -> LV_KEY_LEFT (focus prev) and DOWN -> LV_KEY_RIGHT (focus next).
         * In LVGL encoder edit mode, LV_KEY_LEFT decrements spinboxes while LV_KEY_RIGHT increments them. Swapping
         * them while editing restores natural UP = increase, DOWN = decrease semantics without changing menu
         * navigation.
         *
         * @param data Input sample to adjust in place.
         * @param editing True when the active LVGL group is in edit mode.
         */
        static void mapEditDirection(lv_indev_data_t &data, bool editing)
        {
            if (!editing)
            {
                return;
            }
            if (data.key == LV_KEY_LEFT)
            {
                data.key = LV_KEY_RIGHT;
            }
            else if (data.key == LV_KEY_RIGHT)
            {
                data.key = LV_KEY_LEFT;
            }
            if (data.enc_diff != 0)
            {
                data.enc_diff = static_cast<int16_t>(-data.enc_diff);
            }
        }

        /**
         * @brief Reset internal swallow state.
         */
        void reset()
        {
            mSwallowUntilRelease = false;
            mEnterHeldContinuously = false;
            mAnyKeyHeld = false;
        }

    private:
        static void consume(lv_indev_data_t &data)
        {
            data.state = LV_INDEV_STATE_RELEASED;
            data.key = 0U;
            data.enc_diff = 0;
        }

        bool mSwallowUntilRelease{false};
        bool mEnterHeldContinuously{false};
        bool mAnyKeyHeld{false};
    };
} // namespace hmi_ui

#endif // HMI_UI_WAKE_KEY_FILTER_H
