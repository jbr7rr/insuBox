#include "Buzzer.h"
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(buzzer, LOG_LEVEL_DBG);

namespace
{
    constexpr uint32_t NS_PER_SEC = 1000000000UL;
    constexpr uint32_t SILENCE_PERIOD_NS = 1000000UL; // 1 kHz; safely within 16-bit MCPWM timer range
    constexpr int MIN_FREQUENCY_HZ = 20;
    constexpr int MAX_FREQUENCY_HZ = 20000;
} // namespace

Buzzer::Buzzer()
    : Buzzer(PWM_DT_SPEC_GET_OR(DT_ALIAS(pwm_buzzer), {0}), PWM_DT_SPEC_GET_OR(DT_ALIAS(pwm_buzzer_n), {0}))
{
}

Buzzer::Buzzer(const struct pwm_dt_spec &pwmP, const struct pwm_dt_spec &pwmN) : mPwmBuzzer(pwmP), mPwmBuzzerN(pwmN)
{
    if (!device_is_ready(mPwmBuzzer.dev))
    {
        LOG_ERR("PWM device not ready");
        return;
    }

    if (mPwmBuzzerN.dev != nullptr && !device_is_ready(mPwmBuzzerN.dev))
    {
        LOG_ERR("Complementary buzzer PWM device not ready");
        return;
    }

    k_work_init_delayable(&mWork, workHandler);
}

void Buzzer::playTune(const Tune *tune, float volume)
{
    if (!tune)
    {
        LOG_ERR("Invalid tune");
        return;
    }

    if (!device_is_ready(mPwmBuzzer.dev))
    {
        LOG_ERR("PWM device not ready");
        return;
    }

    stop();
    mVolume = (volume < 0.0f) ? 0.0f : (volume > 1.0f) ? 1.0f : volume;
    mCurrentTune = tune;
    mNoteIndex = 0;
    int ret = k_work_schedule(&mWork, K_NO_WAIT);
    if (ret < 0)
    {
        LOG_ERR("Failed to schedule buzzer work (%d)", ret);
    }
}

void Buzzer::silenceOutputs()
{
    int ret = pwm_set_dt(&mPwmBuzzer, SILENCE_PERIOD_NS, 0);
    if (ret < 0)
    {
        LOG_ERR("Failed to silence buzzer PWM (%d)", ret);
    }
    if (mPwmBuzzerN.dev != nullptr && device_is_ready(mPwmBuzzerN.dev))
    {
        // Clear PWM_POLARITY_INVERTED on a local copy and drive 0% duty so both BUZZ_P and BUZZ_N
        // rest at 0 V AND pwm_nrfx releases the channel even with CONFIG_PWM_NRFX_NO_GLITCH_DUTY_100=y.
        struct pwm_dt_spec idleSpec = mPwmBuzzerN;
        idleSpec.flags = static_cast<pwm_flags_t>(idleSpec.flags & ~PWM_POLARITY_INVERTED);
        const int nRet = pwm_set_dt(&idleSpec, SILENCE_PERIOD_NS, 0);
        if (nRet < 0)
        {
            LOG_ERR("Failed to silence complementary buzzer PWM (%d)", nRet);
        }
    }
}

void Buzzer::stop()
{
    if (!device_is_ready(mPwmBuzzer.dev))
    {
        LOG_ERR("PWM device not ready");
        return;
    }

    (void)k_work_cancel_delayable(&mWork);
    silenceOutputs();
}

void Buzzer::workHandler(struct k_work *work)
{
    if (!work)
    {
        LOG_ERR("Invalid work pointer");
        return;
    }

    Buzzer *self = CONTAINER_OF(work, Buzzer, mWork);

    if (!self->mCurrentTune)
    {
        LOG_ERR("No tune to play");
        return;
    }

    if (!device_is_ready(self->mPwmBuzzer.dev))
    {
        LOG_ERR("PWM device not ready");
        return;
    }

    const Tune &note = self->mCurrentTune[self->mNoteIndex];

    if (note.frequency == 0 && note.duration_ms == 0)
    {
        self->stop(); // End of tune
        return;
    }

    uint32_t periodNs = SILENCE_PERIOD_NS;
    uint32_t pulseNs = 0;
    if (note.frequency > MIN_FREQUENCY_HZ && note.frequency < MAX_FREQUENCY_HZ)
    {
        periodNs = NS_PER_SEC / static_cast<uint32_t>(note.frequency);
        pulseNs = static_cast<uint32_t>(periodNs * 0.5f * self->mVolume);
    }

    if (pulseNs == 0U)
    {
        self->silenceOutputs();
    }
    else
    {
        if (self->mPwmBuzzerN.dev != nullptr)
        {
            // When both channels share one PWM instance (e.g. nRF54L pwm22), idle both channels
            // first so pwm_nrfx allows changing the shared period between consecutive notes.
            self->silenceOutputs();
        }
        int ret = pwm_set_dt(&self->mPwmBuzzer, periodNs, pulseNs);
        if (ret < 0)
        {
            LOG_ERR("Failed to set buzzer PWM (%d)", ret);
        }
        if (self->mPwmBuzzerN.dev != nullptr && device_is_ready(self->mPwmBuzzerN.dev))
        {
            const int nRet = pwm_set_dt(&self->mPwmBuzzerN, periodNs, pulseNs);
            if (nRet < 0)
            {
                LOG_ERR("Failed to set complementary buzzer PWM (%d)", nRet);
            }
        }
    }
    self->mNoteIndex++;

    const int schedRet = k_work_schedule(&self->mWork, K_MSEC(note.duration_ms));
    if (schedRet < 0)
    {
        LOG_ERR("Failed to schedule next buzzer note (%d)", schedRet);
    }
}
