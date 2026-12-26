#include "MockPwm.h"

extern "C" {
DEFINE_FFF_GLOBALS;

DEFINE_FAKE_VALUE_FUNC(bool, pwm_is_ready_dt, const struct pwm_dt_spec *);
DEFINE_FAKE_VALUE_FUNC(int, pwm_set_dt, const struct pwm_dt_spec *, uint32_t, uint32_t);
}
