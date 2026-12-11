#ifndef DRV8428_DRIVER_H
#define DRV8428_DRIVER_H

#include <pump/insubox/motor/IStepperDriver.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/pwm.h>

struct Drv8428Config
{
    struct gpio_dt_spec sleepPin;
    struct gpio_dt_spec enPin;
    struct gpio_dt_spec faultPin;
    struct gpio_dt_spec m0Pin;
    struct gpio_dt_spec m1Pin;
    struct gpio_dt_spec stepPin;
    struct gpio_dt_spec dirPin;
    struct pwm_dt_spec vrefPwm;
};

#define DRV8428_DT_CONFIG_GET(node_id)                                                                                 \
    Drv8428Config                                                                                                      \
    {                                                                                                                  \
        GPIO_DT_SPEC_GET(node_id, sleep_gpios), GPIO_DT_SPEC_GET(node_id, en_gpios),                                   \
            GPIO_DT_SPEC_GET(node_id, fault_gpios), GPIO_DT_SPEC_GET(node_id, m0_gpios),                               \
            GPIO_DT_SPEC_GET(node_id, m1_gpios), GPIO_DT_SPEC_GET(node_id, step_gpios),                                \
            GPIO_DT_SPEC_GET(node_id, dir_gpios), PWM_DT_SPEC_GET(node_id),                                            \
    }

class Drv8428Driver : public IStepperDriver
{
public:
    Drv8428Driver(const Drv8428Config &config, IStepperDriverCallback &callback);
    ~Drv8428Driver() override;

    bool isReady() const;

    int setMicrostep(MicrostepMode mode) override;
    int setSleep(bool sleeping) override;
    int setEnable(bool enabled) override;
    int setVrefPwm(uint32_t periodNs, uint32_t pulseNs) override;
    int setDirection(bool forward) override;

    int pulseStep() override;

    int enableFaultIrq() override;
    int disableFaultIrq() override;
    int isFaultActive(bool &faulted) const override;

private:
    enum class ModePinLevel : uint8_t
    {
        Low,
        High,
        HiZ,
    };

    struct FaultCallback
    {
        Drv8428Driver *driver;
        struct gpio_callback cb;
    };

    const Drv8428Config mConfig;
    IStepperDriverCallback &mCallback;
    FaultCallback mFaultCb = {};
    bool mReady = false;
    bool mFaultCallbackAdded = false;

    bool checkDevicesReady() const;
    int configureSafeIdleState();
    int configureModePin(const struct gpio_dt_spec &pin, ModePinLevel level) const;

    static void faultIrqHandler(const struct device *port, struct gpio_callback *cb, gpio_port_pins_t pins);
};

#endif // DRV8428_DRIVER_H
