#ifndef ZEPHYR_INCLUDE_DRIVERS_PWM_H_
#define ZEPHYR_INCLUDE_DRIVERS_PWM_H_

#include <stdbool.h>
#include <stdint.h>
#include <zephyr/device.h>
#include <zephyr/dt-bindings/pwm/pwm.h>
#include <zephyr/types.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t pwm_flags_t;

struct pwm_dt_spec
{
    const struct device *dev;
    uint32_t channel;
    uint32_t period;
    pwm_flags_t flags;
};

#define PWM_DT_SPEC_GET_OR(node_id, default_value) default_value

bool pwm_is_ready_dt(const struct pwm_dt_spec *spec);
int pwm_set_dt(const struct pwm_dt_spec *spec, uint32_t period, uint32_t pulse);

#ifdef __cplusplus
}
#endif

#endif /* ZEPHYR_INCLUDE_DRIVERS_PWM_H_ */
