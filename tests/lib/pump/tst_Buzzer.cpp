#include "Buzzer.h"
#include "mocks/MockGpio.h"

#include <errno.h>
#include <gtest/gtest.h>
#include <zephyr/kernel.h>

#include <vector>

namespace
{
    struct SharedPwmNrfxSim
    {
        uint32_t activeMask = 0U;
        uint32_t currentPeriod = 0U;
        bool ch0LevelHigh = false;
        bool ch1LevelHigh = false;
        int periodRejectCount = 0;
        std::vector<uint32_t> ch0ActivePeriods;
        std::vector<uint32_t> ch1ActivePeriods;
    };

    SharedPwmNrfxSim *sPwmSim = nullptr;

    // Mirrors Zephyr pwm_nrfx.c::pwm_period_check_and_set() with CONFIG_PWM_NRFX_NO_GLITCH_DUTY_100=y
    // (as enabled on nRF54LM20A): 100% duty (pulse == period) keeps needsPwm=true; only pulse == 0 idles.
    int fakeSharedPwmSetDt(const struct pwm_dt_spec *spec, uint32_t period, uint32_t pulse)
    {
        if (sPwmSim == nullptr || spec == nullptr)
        {
            return -EINVAL;
        }

        const bool inverted = ((spec->flags & PWM_POLARITY_INVERTED) != 0U);
        const bool needsPwm = (pulse > 0U);

        if (needsPwm)
        {
            if (period != sPwmSim->currentPeriod)
            {
                if (((sPwmSim->activeMask & ~BIT(spec->channel)) != 0U) && (sPwmSim->currentPeriod != 0U))
                {
                    sPwmSim->periodRejectCount++;
                    return -EINVAL;
                }
                sPwmSim->currentPeriod = period;
            }
            sPwmSim->activeMask |= BIT(spec->channel);
            if (spec->channel == 0U)
            {
                sPwmSim->ch0ActivePeriods.push_back(period);
            }
            else if (spec->channel == 1U)
            {
                sPwmSim->ch1ActivePeriods.push_back(period);
            }
        }
        else
        {
            const bool outHigh = ((pulse != 0U) ^ inverted);
            if (spec->channel == 0U)
            {
                sPwmSim->ch0LevelHigh = outHigh;
            }
            else if (spec->channel == 1U)
            {
                sPwmSim->ch1LevelHigh = outHigh;
            }
            sPwmSim->activeMask &= ~BIT(spec->channel);
        }

        return 0;
    }

    const struct device sFakePwm22 = {
        .name = "pwm22",
        .state = nullptr,
    };
    struct device_state sReadyState = {
        .init_res = 0,
        .initialized = true,
    };
    const struct device sReadyPwm22 = {
        .name = "pwm22",
        .state = &sReadyState,
    };
} // namespace

TEST(BuzzerDifferentialTest, ConsecutiveNotesAtDifferentFrequenciesUpdateSharedPeriodAndIdleLowAtEnd)
{
    // Arrange
    MockZephyrGpioPwm mockPwm;
    mockPwm.setup();
    SharedPwmNrfxSim sim;
    sPwmSim = &sim;
    pwm_set_dt_fake.custom_fake = fakeSharedPwmSetDt;

    const struct pwm_dt_spec pwmP = {&sReadyPwm22, 0U, 0U, PWM_POLARITY_NORMAL};
    const struct pwm_dt_spec pwmN = {&sReadyPwm22, 1U, 0U, PWM_POLARITY_INVERTED};
    Buzzer buzzer(pwmP, pwmN);

    static const Tune twoPitchTune[] = {{NOTE_C5, 30}, {NOTE_E5, 30}, {0, 0}};
    const uint32_t expectedPeriod1 = 1000000000UL / static_cast<uint32_t>(NOTE_C5);
    const uint32_t expectedPeriod2 = 1000000000UL / static_cast<uint32_t>(NOTE_E5);

    // Act — play two consecutive notes with no rest between them and wait for completion
    buzzer.playTune(twoPitchTune, 1.0f);
    k_msleep(120);

    // Assert — zero shared-period rejections, both channels played both pitches, both rest LOW at end
    EXPECT_EQ(sim.periodRejectCount, 0);
    ASSERT_EQ(sim.ch0ActivePeriods.size(), 2U);
    ASSERT_EQ(sim.ch1ActivePeriods.size(), 2U);
    EXPECT_EQ(sim.ch0ActivePeriods[0], expectedPeriod1);
    EXPECT_EQ(sim.ch1ActivePeriods[0], expectedPeriod1);
    EXPECT_EQ(sim.ch0ActivePeriods[1], expectedPeriod2);
    EXPECT_EQ(sim.ch1ActivePeriods[1], expectedPeriod2);
    EXPECT_EQ(sim.activeMask, 0U);
    EXPECT_FALSE(sim.ch0LevelHigh);
    EXPECT_FALSE(sim.ch1LevelHigh);

    sPwmSim = nullptr;
}
