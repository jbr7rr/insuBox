#ifndef MOCK_PWM_H
#define MOCK_PWM_H

#include <zephyr/drivers/pwm.h>
#include <zephyr/fff.h>

#ifdef __cplusplus
extern "C" {
#endif

DECLARE_FAKE_VALUE_FUNC(bool, pwm_is_ready_dt, const struct pwm_dt_spec *);
DECLARE_FAKE_VALUE_FUNC(int, pwm_set_dt, const struct pwm_dt_spec *, uint32_t, uint32_t);

#ifdef __cplusplus
}
#endif

class MockPwm
{
public:
    void setup()
    {
        FFF_RESET_HISTORY();
        RESET_FAKE(pwm_is_ready_dt);
        RESET_FAKE(pwm_set_dt);
    }
};

#endif // MOCK_PWM_H
