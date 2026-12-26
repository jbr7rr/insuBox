#include "MockGpio.h"

extern "C" {
DEFINE_FFF_GLOBALS;

DEFINE_FAKE_VALUE_FUNC(bool, gpio_is_ready_dt, const struct gpio_dt_spec *);
DEFINE_FAKE_VALUE_FUNC(int, gpio_pin_configure_dt, const struct gpio_dt_spec *, gpio_flags_t);
DEFINE_FAKE_VALUE_FUNC(int, gpio_pin_interrupt_configure_dt, const struct gpio_dt_spec *, gpio_flags_t);
DEFINE_FAKE_VALUE_FUNC(int, gpio_pin_set_dt, const struct gpio_dt_spec *, int);
DEFINE_FAKE_VALUE_FUNC(int, gpio_pin_get_dt, const struct gpio_dt_spec *);
DEFINE_FAKE_VOID_FUNC(gpio_init_callback, struct gpio_callback *, gpio_callback_handler_t, gpio_port_pins_t);
DEFINE_FAKE_VALUE_FUNC(int, gpio_add_callback_dt, const struct gpio_dt_spec *, struct gpio_callback *);
DEFINE_FAKE_VALUE_FUNC(int, gpio_remove_callback_dt, const struct gpio_dt_spec *, struct gpio_callback *);

DEFINE_FAKE_VALUE_FUNC(bool, pwm_is_ready_dt, const struct pwm_dt_spec *);
DEFINE_FAKE_VALUE_FUNC(int, pwm_set_dt, const struct pwm_dt_spec *, uint32_t, uint32_t);
}
