#include <pump/insubox/motor/Drv8428Driver.h>

#include <errno.h>
#include <zephyr/kernel.h>

#define LOG_LEVEL LOG_LEVEL_DBG
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_drv8428);

namespace
{
    // DRV8428 datasheet (SLOSE54C, section 6.6): t_WH(STEP) >= 970 ns, t_WL(STEP) >= 970 ns.
    // A 2 us active pulse provides >2x timing margin.
    constexpr uint32_t STEP_PULSE_WIDTH_US = 2U;
    constexpr uint32_t DEFAULT_VREF_PERIOD_NS = 10000U;
} // namespace

Drv8428Driver::Drv8428Driver(const Drv8428Config &config, IStepperDriverCallback &callback)
    : mConfig(config), mCallback(callback)
{
    if (!checkDevicesReady())
    {
        LOG_ERR("DRV8428 GPIO or PWM devices are not ready");
        return;
    }

    const int idleErr = configureSafeIdleState();
    if (idleErr != 0)
    {
        LOG_ERR("Failed to configure DRV8428 safe idle state: %d", idleErr);
        return;
    }

    mFaultCb.driver = this;
    gpio_init_callback(&mFaultCb.cb, faultIrqHandler, BIT(mConfig.faultPin.pin));
    const int cbErr = gpio_add_callback_dt(&mConfig.faultPin, &mFaultCb.cb);
    if (cbErr != 0)
    {
        LOG_ERR("Failed to register DRV8428 fault GPIO callback: %d", cbErr);
        return;
    }

    mReady = true;
}

Drv8428Driver::~Drv8428Driver()
{
    if (!mReady)
    {
        return;
    }

    (void)disableFaultIrq();
    (void)gpio_remove_callback_dt(&mConfig.faultPin, &mFaultCb.cb);
    (void)setEnable(false);
    (void)setSleep(true);
    const uint32_t periodNs = (mConfig.vrefPwm.period > 0U) ? mConfig.vrefPwm.period : DEFAULT_VREF_PERIOD_NS;
    (void)setVrefPwm(periodNs, 0U);
    mReady = false;
}

bool Drv8428Driver::checkDevicesReady() const
{
    const struct gpio_dt_spec *const gpioPins[] = {
        &mConfig.sleepPin, &mConfig.enPin,   &mConfig.faultPin, &mConfig.m0Pin,
        &mConfig.m1Pin,    &mConfig.stepPin, &mConfig.dirPin,
    };
    for (const struct gpio_dt_spec *pin : gpioPins)
    {
        if (!gpio_is_ready_dt(pin))
        {
            LOG_ERR("DRV8428 GPIO port not ready (pin %u)", pin->pin);
            return false;
        }
    }

    if (!pwm_is_ready_dt(&mConfig.vrefPwm))
    {
        LOG_ERR("DRV8428 VREF PWM device not ready");
        return false;
    }

    return true;
}

int Drv8428Driver::configureSafeIdleState()
{
    int err = gpio_pin_configure_dt(&mConfig.faultPin, GPIO_INPUT);
    if (err != 0)
    {
        LOG_ERR("Failed to configure FAULT pin: %d", err);
        return err;
    }

    err = gpio_pin_interrupt_configure_dt(&mConfig.faultPin, GPIO_INT_DISABLE);
    if (err != 0)
    {
        LOG_ERR("Failed to disable FAULT IRQ during init: %d", err);
        return err;
    }

    struct PinInit
    {
        const struct gpio_dt_spec *spec;
        gpio_flags_t flags;
    };
    const PinInit outputPins[] = {
        {&mConfig.enPin, GPIO_OUTPUT_INACTIVE},   {&mConfig.sleepPin, GPIO_OUTPUT_ACTIVE},
        {&mConfig.stepPin, GPIO_OUTPUT_INACTIVE}, {&mConfig.dirPin, GPIO_OUTPUT_INACTIVE},
        {&mConfig.m0Pin, GPIO_OUTPUT_INACTIVE},   {&mConfig.m1Pin, GPIO_OUTPUT_INACTIVE},
    };
    for (const PinInit &pin : outputPins)
    {
        err = gpio_pin_configure_dt(pin.spec, pin.flags);
        if (err != 0)
        {
            LOG_ERR("Failed to configure DRV8428 output pin: %d", err);
            return err;
        }
    }

    const uint32_t periodNs = (mConfig.vrefPwm.period > 0U) ? mConfig.vrefPwm.period : DEFAULT_VREF_PERIOD_NS;
    err = pwm_set_dt(&mConfig.vrefPwm, periodNs, 0U);
    if (err != 0)
    {
        LOG_ERR("Failed to zero VREF PWM during init: %d", err);
        return err;
    }

    return 0;
}

int Drv8428Driver::setMicrostep(MicrostepMode mode)
{
    if (!mReady)
    {
        LOG_ERR("DRV8428 driver is not ready");
        return -ENODEV;
    }

    // DRV8428 Table 7-2 microstep mode mapping (SLOSE54C, section 7.3.3).
    gpio_flags_t m0Flags = GPIO_OUTPUT_INACTIVE;
    gpio_flags_t m1Flags = GPIO_OUTPUT_INACTIVE;
    switch (mode)
    {
    case MicrostepMode::Full:
        m0Flags = GPIO_OUTPUT_INACTIVE;
        m1Flags = GPIO_OUTPUT_INACTIVE;
        break;
    case MicrostepMode::HalfNonCircular:
        m0Flags = GPIO_OUTPUT_ACTIVE;
        m1Flags = GPIO_OUTPUT_INACTIVE;
        break;
    case MicrostepMode::Half:
        m0Flags = GPIO_DISCONNECTED;
        m1Flags = GPIO_OUTPUT_INACTIVE;
        break;
    case MicrostepMode::Quarter:
        m0Flags = GPIO_OUTPUT_INACTIVE;
        m1Flags = GPIO_OUTPUT_ACTIVE;
        break;
    case MicrostepMode::Eighth:
        m0Flags = GPIO_OUTPUT_ACTIVE;
        m1Flags = GPIO_OUTPUT_ACTIVE;
        break;
    case MicrostepMode::Sixteenth:
        m0Flags = GPIO_DISCONNECTED;
        m1Flags = GPIO_OUTPUT_ACTIVE;
        break;
    case MicrostepMode::ThirtySecond:
        m0Flags = GPIO_OUTPUT_INACTIVE;
        m1Flags = GPIO_DISCONNECTED;
        break;
    default:
        LOG_ERR("Unsupported DRV8428 microstep mode: %u", static_cast<unsigned int>(mode));
        return -ENOTSUP;
    }

    const int m0Err = gpio_pin_configure_dt(&mConfig.m0Pin, m0Flags);
    if (m0Err != 0)
    {
        LOG_ERR("Failed to configure DRV8428 M0 pin: %d", m0Err);
        return m0Err;
    }

    const int m1Err = gpio_pin_configure_dt(&mConfig.m1Pin, m1Flags);
    if (m1Err != 0)
    {
        LOG_ERR("Failed to configure DRV8428 M1 pin: %d", m1Err);
        return m1Err;
    }

    return 0;
}

int Drv8428Driver::setSleep(bool sleeping)
{
    if (!mReady)
    {
        LOG_ERR("DRV8428 driver is not ready");
        return -ENODEV;
    }

    const int err = gpio_pin_set_dt(&mConfig.sleepPin, sleeping ? 1 : 0);
    if (err != 0)
    {
        LOG_ERR("Failed to set DRV8428 nSLEEP=%d: %d", sleeping ? 1 : 0, err);
        return err;
    }

    return 0;
}

int Drv8428Driver::setEnable(bool enabled)
{
    if (!mReady)
    {
        LOG_ERR("DRV8428 driver is not ready");
        return -ENODEV;
    }

    const int err = gpio_pin_set_dt(&mConfig.enPin, enabled ? 1 : 0);
    if (err != 0)
    {
        LOG_ERR("Failed to set DRV8428 EN=%d: %d", enabled ? 1 : 0, err);
        return err;
    }

    return 0;
}

int Drv8428Driver::setVrefPwm(uint32_t periodNs, uint32_t pulseNs)
{
    if (!mReady)
    {
        LOG_ERR("DRV8428 driver is not ready");
        return -ENODEV;
    }

    if (periodNs == 0U || pulseNs > periodNs)
    {
        LOG_ERR("Invalid VREF PWM parameters: period=%u ns, pulse=%u ns", periodNs, pulseNs);
        return -EINVAL;
    }

    const int err = pwm_set_dt(&mConfig.vrefPwm, periodNs, pulseNs);
    if (err != 0)
    {
        LOG_ERR("Failed to set DRV8428 VREF PWM: %d", err);
        return err;
    }

    return 0;
}

int Drv8428Driver::setDirection(bool forward)
{
    if (!mReady)
    {
        LOG_ERR("DRV8428 driver is not ready");
        return -ENODEV;
    }

    const int err = gpio_pin_set_dt(&mConfig.dirPin, forward ? 1 : 0);
    if (err != 0)
    {
        LOG_ERR("Failed to set DRV8428 DIR=%d: %d", forward ? 1 : 0, err);
        return err;
    }

    return 0;
}

int Drv8428Driver::pulseStep()
{
    if (!mReady)
    {
        return -ENODEV;
    }

    const int highErr = gpio_pin_set_dt(&mConfig.stepPin, 1);
    if (highErr != 0)
    {
        return highErr;
    }

    k_busy_wait(STEP_PULSE_WIDTH_US);

    const int lowErr = gpio_pin_set_dt(&mConfig.stepPin, 0);
    if (lowErr != 0)
    {
        return lowErr;
    }

    return 0;
}

int Drv8428Driver::enableFaultIrq()
{
    if (!mReady)
    {
        LOG_ERR("DRV8428 driver is not ready");
        return -ENODEV;
    }

    // Level-triggered active-low interrupt prevents missing a fault that asserted
    // immediately before arming; the ISR masks the IRQ before returning.
    const int err = gpio_pin_interrupt_configure_dt(&mConfig.faultPin, GPIO_INT_LEVEL_ACTIVE);
    if (err != 0)
    {
        LOG_ERR("Failed to enable DRV8428 fault IRQ: %d", err);
        return err;
    }

    return 0;
}

int Drv8428Driver::disableFaultIrq()
{
    if (!mReady)
    {
        return -ENODEV;
    }

    const int err = gpio_pin_interrupt_configure_dt(&mConfig.faultPin, GPIO_INT_DISABLE);
    if (err != 0)
    {
        return err;
    }

    return 0;
}

int Drv8428Driver::isFaultActive(bool &faulted) const
{
    if (!mReady)
    {
        LOG_ERR("DRV8428 driver is not ready");
        return -ENODEV;
    }

    const int pinVal = gpio_pin_get_dt(&mConfig.faultPin);
    if (pinVal < 0)
    {
        LOG_ERR("Failed to read DRV8428 fault pin: %d", pinVal);
        return pinVal;
    }

    faulted = (pinVal > 0);
    return 0;
}

void Drv8428Driver::faultIrqHandler(const struct device *port, struct gpio_callback *cb, gpio_port_pins_t pins)
{
    (void)pins;
    if (port == nullptr || cb == nullptr)
    {
        return;
    }

    FaultCallback *wrapper = CONTAINER_OF(cb, FaultCallback, cb);
    if (wrapper->driver == nullptr)
    {
        return;
    }

    wrapper->driver->mCallback.onDriverFault();
}
