#ifndef HMI_UI_VFB_ENCODER_HARNESS_H
#define HMI_UI_VFB_ENCODER_HARNESS_H

#include <WakeKeyFilter.h>
#include <cstdint>
#include <lvgl.h>

namespace hmi_test
{
    /**
     * @brief Reusable headless `LV_INDEV_TYPE_ENCODER` driver for VFB click-through tests.
     *
     * @details Mirrors `InsuBoxHmiDevice`'s encoder + `WakeKeyFilter` pipeline so tests can drive real
     * multi-screen 3-button flows (UP, DOWN, ENTER click, ENTER long-press, ENTER 1.5 s hold, and
     * post-hold release swallowing) through LVGL's actual input and focus machinery.
     */
    class VfbEncoderHarness
    {
    public:
        /**
         * @brief Create and attach a headless encoder input device to @p group.
         *
         * @param group LVGL focus group (defaults to `lv_group_get_default()`).
         */
        void init(lv_group_t *group = nullptr)
        {
            cleanup();
            mWakeFilter.reset();
            mPressed = false;
            mKey = LV_KEY_ENTER;
            mPendingDiff = 0;
            mDisplayOn = true;

            mIndev = lv_indev_create();
            lv_indev_set_type(mIndev, LV_INDEV_TYPE_ENCODER);
            lv_indev_set_user_data(mIndev, this);
            lv_indev_set_read_cb(mIndev, [](lv_indev_t *indev, lv_indev_data_t *data) {
                auto *self = static_cast<VfbEncoderHarness *>(lv_indev_get_user_data(indev));
                if (self != nullptr)
                {
                    self->readInput(data);
                }
            });
            lv_indev_set_group(mIndev, (group != nullptr) ? group : lv_group_get_default());
        }

        /**
         * @brief Destroy the headless encoder input device.
         */
        void cleanup()
        {
            if (mIndev != nullptr)
            {
                lv_indev_delete(mIndev);
                mIndev = nullptr;
            }
        }

        ~VfbEncoderHarness()
        {
            cleanup();
        }

        /**
         * @brief Return the underlying LVGL input device pointer.
         *
         * @return LVGL input device or nullptr.
         */
        lv_indev_t *indev() const
        {
            return mIndev;
        }

        /**
         * @brief Advance LVGL ticks and pump input + timers in 25 ms increments.
         *
         * @param totalMs Total simulated time in milliseconds.
         */
        void tick(uint32_t totalMs)
        {
            uint32_t remaining = totalMs;
            while (remaining > 0U)
            {
                const uint32_t stepMs = (remaining > 25U) ? 25U : remaining;
                lv_tick_inc(stepMs);
                if (mIndev != nullptr)
                {
                    lv_indev_read(mIndev);
                }
                lv_timer_handler();
                remaining -= stepMs;
            }
        }

        /**
         * @brief Press physical UP button (LV_KEY_LEFT in DTS: previous item in menus, increment in edit mode).
         *
         * @param count Number of UP presses.
         */
        void pressUp(int16_t count = 1)
        {
            step(static_cast<int16_t>(-count));
        }

        /**
         * @brief Press physical DOWN button (LV_KEY_RIGHT in DTS: next item in menus, decrement in edit mode).
         *
         * @param count Number of DOWN presses.
         */
        void pressDown(int16_t count = 1)
        {
            step(count);
        }

        /**
         * @brief Inject encoder rotation steps (+1 = DOWN/next, -1 = UP/prev).
         *
         * @param steps Signed step count.
         */
        void step(int16_t steps)
        {
            const int16_t dir = (steps >= 0) ? 1 : -1;
            const int16_t count = (steps >= 0) ? steps : static_cast<int16_t>(-steps);
            for (int16_t i = 0; i < count; ++i)
            {
                mPendingDiff = dir;
                if (mIndev != nullptr)
                {
                    lv_indev_read(mIndev);
                }
                lv_tick_inc(20U);
                lv_timer_handler();
            }
        }

        /**
         * @brief Inject a raw keypad sample (key + pressed/released state) matching Zephyr `lvgl_keypad_input`.
         *
         * @param key LVGL key code (`LV_KEY_ENTER`, `LV_KEY_LEFT`, `LV_KEY_RIGHT`).
         * @param state Pressed or released state.
         */
        void setRawKey(uint32_t key, lv_indev_state_t state)
        {
            mKey = key;
            mPressed = (state == LV_INDEV_STATE_PRESSED);
            if (mIndev != nullptr)
            {
                lv_indev_read(mIndev);
            }
            lv_timer_handler();
        }

        /**
         * @brief Return whether ENTER is continuously held with no intervening key or swallow.
         *
         * @return True only while raw ENTER is continuously held.
         */
        bool isEnterHeldContinuously() const
        {
            return mWakeFilter.isEnterHeldContinuously();
        }

        /**
         * @brief Engage release swallowing if any key is currently held (matching modal takeover).
         */
        void swallowUntilReleaseIfHeld()
        {
            if (mWakeFilter.isAnyKeyHeld())
            {
                mWakeFilter.swallowUntilRelease();
            }
        }

        /**
         * @brief Press and hold ENTER without releasing yet.
         */
        void pressEnter()
        {
            mKey = LV_KEY_ENTER;
            mPressed = true;
            if (mIndev != nullptr)
            {
                lv_indev_read(mIndev);
            }
            lv_timer_handler();
        }

        /**
         * @brief Release ENTER.
         */
        void releaseEnter()
        {
            mKey = LV_KEY_ENTER;
            mPressed = false;
            if (mIndev != nullptr)
            {
                lv_indev_read(mIndev);
            }
            lv_tick_inc(20U);
            lv_timer_handler();
        }

        /**
         * @brief Perform a short ENTER click (press, 30 ms, release).
         */
        void clickEnter()
        {
            pressEnter();
            tick(30U);
            releaseEnter();
            tick(20U);
        }

        /**
         * @brief Perform an ENTER long-press (e.g. to exit spinbox edit mode).
         *
         * @param holdMs Duration to hold ENTER in milliseconds.
         */
        void longPressEnter(uint32_t holdMs = 550U)
        {
            pressEnter();
            tick(holdMs);
            releaseEnter();
            tick(20U);
        }

        /**
         * @brief Engage release swallowing (matching `InsuBoxHmiDevice` after HoldConfirm completion).
         */
        void swallowUntilRelease()
        {
            mWakeFilter.swallowUntilRelease();
            if (mIndev != nullptr)
            {
                lv_indev_wait_release(mIndev);
            }
        }

    private:
        lv_indev_t *mIndev{nullptr};
        hmi_ui::WakeKeyFilter mWakeFilter{};
        bool mPressed{false};
        uint32_t mKey{LV_KEY_ENTER};
        int16_t mPendingDiff{0};
        bool mDisplayOn{true};

        void readInput(lv_indev_data_t *data)
        {
            data->key = mKey;
            data->state = mPressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
            data->enc_diff = mPendingDiff;
            mPendingDiff = 0;

            bool shouldWake = false;
            const bool swallowed = mWakeFilter.filter(*data, mDisplayOn, shouldWake);
            if (shouldWake)
            {
                mDisplayOn = true;
            }
            if (!swallowed && mDisplayOn && mIndev != nullptr)
            {
                lv_group_t *group = lv_indev_get_group(mIndev);
                hmi_ui::WakeKeyFilter::mapEditDirection(*data, group != nullptr && lv_group_get_editing(group));
            }
        }
    };
} // namespace hmi_test

#endif // HMI_UI_VFB_ENCODER_HARNESS_H
