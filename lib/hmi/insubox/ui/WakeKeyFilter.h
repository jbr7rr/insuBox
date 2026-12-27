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
            const bool hasActivity = (data.state == LV_INDEV_STATE_PRESSED) || (data.enc_diff != 0);

            if (!displayOn)
            {
                if (hasActivity)
                {
                    shouldWake = true;
                    if (data.state == LV_INDEV_STATE_PRESSED)
                    {
                        mSwallowUntilRelease = true;
                    }
                    consume(data);
                    return true;
                }
                return false;
            }

            if (mSwallowUntilRelease)
            {
                if (data.state == LV_INDEV_STATE_RELEASED)
                {
                    mSwallowUntilRelease = false;
                }
                consume(data);
                return true;
            }

            return false;
        }

        /**
         * @brief Reset internal swallow state.
         */
        void reset()
        {
            mSwallowUntilRelease = false;
        }

    private:
        static void consume(lv_indev_data_t &data)
        {
            data.state = LV_INDEV_STATE_RELEASED;
            data.key = 0U;
            data.enc_diff = 0;
        }

        bool mSwallowUntilRelease{false};
    };
} // namespace hmi_ui

#endif // HMI_UI_WAKE_KEY_FILTER_H
