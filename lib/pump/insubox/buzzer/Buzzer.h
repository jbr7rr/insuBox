#ifndef BUZZER_H
#define BUZZER_H

#include "Tunes.h"
#include <zephyr/device.h>
#include <zephyr/drivers/pwm.h>
#include <zephyr/kernel.h>

class Buzzer
{
public:
    Buzzer();
    Buzzer(const struct pwm_dt_spec &pwmP, const struct pwm_dt_spec &pwmN = {0});

    /**
     * @brief Play a tune on the buzzer. (async)
     *
     * @param tune Pointer to the tune to play.
     * @param volume Volume level (0.0 to 1.0).
     */
    void playTune(const Tune *tune, float volume = 1.0);

    /**
     * @brief Stop playing the current tune.
     */
    void stop();

private:
    const struct pwm_dt_spec mPwmBuzzer;
    const struct pwm_dt_spec mPwmBuzzerN;

    float mVolume = 1.0;
    const Tune *mCurrentTune = nullptr;
    size_t mNoteIndex = 0;

    struct k_work_delayable mWork;

    void silenceOutputs();
    static void workHandler(struct k_work *work);
};

#endif // BUZZER_H
