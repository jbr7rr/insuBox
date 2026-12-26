#ifndef MOCK_GPIO_H
#define MOCK_GPIO_H

#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/pwm.h>
#include <zephyr/fff.h>
#include <zephyr/kernel.h>

#ifdef __cplusplus
extern "C" {
#endif

DECLARE_FAKE_VALUE_FUNC(bool, gpio_is_ready_dt, const struct gpio_dt_spec *);
DECLARE_FAKE_VALUE_FUNC(int, gpio_pin_configure_dt, const struct gpio_dt_spec *, gpio_flags_t);
DECLARE_FAKE_VALUE_FUNC(int, gpio_pin_interrupt_configure_dt, const struct gpio_dt_spec *, gpio_flags_t);
DECLARE_FAKE_VALUE_FUNC(int, gpio_pin_set_dt, const struct gpio_dt_spec *, int);
DECLARE_FAKE_VALUE_FUNC(int, gpio_pin_get_dt, const struct gpio_dt_spec *);
DECLARE_FAKE_VOID_FUNC(gpio_init_callback, struct gpio_callback *, gpio_callback_handler_t, gpio_port_pins_t);
DECLARE_FAKE_VALUE_FUNC(int, gpio_add_callback_dt, const struct gpio_dt_spec *, struct gpio_callback *);
DECLARE_FAKE_VALUE_FUNC(int, gpio_remove_callback_dt, const struct gpio_dt_spec *, struct gpio_callback *);

DECLARE_FAKE_VALUE_FUNC(bool, pwm_is_ready_dt, const struct pwm_dt_spec *);
DECLARE_FAKE_VALUE_FUNC(int, pwm_set_dt, const struct pwm_dt_spec *, uint32_t, uint32_t);

#ifdef __cplusplus
}
#endif

class MockZephyrGpioPwm
{
public:
    void setup()
    {
        FFF_RESET_HISTORY();
        RESET_FAKE(gpio_is_ready_dt);
        RESET_FAKE(gpio_pin_configure_dt);
        RESET_FAKE(gpio_pin_interrupt_configure_dt);
        RESET_FAKE(gpio_pin_set_dt);
        RESET_FAKE(gpio_pin_get_dt);
        RESET_FAKE(gpio_init_callback);
        RESET_FAKE(gpio_add_callback_dt);
        RESET_FAKE(gpio_remove_callback_dt);
        RESET_FAKE(pwm_is_ready_dt);
        RESET_FAKE(pwm_set_dt);
    }
};

#endif // MOCK_GPIO_H
