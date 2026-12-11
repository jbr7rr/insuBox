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

    mFaultCallbackAdded = true;
    mReady = true;
}

Drv8428Driver::~Drv8428Driver()
{
    if (!mReady)
    {
        return;
    }

    (void)disableFaultIrq();
    if (mFaultCallbackAdded)
    {
        (void)gpio_remove_callback_dt(&mConfig.faultPin, &mFaultCb.cb);
        mFaultCallbackAdded = false;
    }

    (void)setEnable(false);
    (void)setSleep(true);
    const uint32_t periodNs = (mConfig.vrefPwm.period > 0U) ? mConfig.vrefPwm.period : DEFAULT_VREF_PERIOD_NS;
    (void)setVrefPwm(periodNs, 0U);
    mReady = false;
}

bool Drv8428Driver::isReady() const
{
    return mReady;
}

bool Drv8428Driver::checkDevicesReady() const
{
    if (!gpio_is_ready_dt(&mConfig.sleepPin) || !gpio_is_ready_dt(&mConfig.enPin) ||
        !gpio_is_ready_dt(&mConfig.faultPin) || !gpio_is_ready_dt(&mConfig.m0Pin))
    {
        LOG_ERR("DRV8428 control/fault/M0 GPIO port not ready");
        return false;
    }

    if (!gpio_is_ready_dt(&mConfig.m1Pin) || !gpio_is_ready_dt(&mConfig.stepPin) ||
        !gpio_is_ready_dt(&mConfig.dirPin) || !pwm_is_ready_dt(&mConfig.vrefPwm))
    {
        LOG_ERR("DRV8428 M1/STEP/DIR GPIO or VREF PWM not ready");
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
        {&mConfig.enPin, GPIO_OUTPUT_INACTIVE},
        {&mConfig.sleepPin, GPIO_OUTPUT_ACTIVE},
        {&mConfig.stepPin, GPIO_OUTPUT_INACTIVE},
        {&mConfig.dirPin, GPIO_OUTPUT_INACTIVE},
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

    err = configureModePin(mConfig.m0Pin, ModePinLevel::Low);
    if (err != 0)
    {
        return err;
    }

    err = configureModePin(mConfig.m1Pin, ModePinLevel::Low);
    if (err != 0)
    {
        return err;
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

int Drv8428Driver::configureModePin(const struct gpio_dt_spec &pin, ModePinLevel level) const
{
    if (!gpio_is_ready_dt(&pin))
    {
        LOG_ERR("Mode GPIO port not ready");
        return -ENODEV;
    }

    gpio_flags_t flags = GPIO_OUTPUT_INACTIVE;
    switch (level)
    {
    case ModePinLevel::Low:
        flags = GPIO_OUTPUT_INACTIVE;
        break;
    case ModePinLevel::High:
        flags = GPIO_OUTPUT_ACTIVE;
        break;
    case ModePinLevel::HiZ:
        flags = GPIO_DISCONNECTED;
        break;
    default:
        LOG_ERR("Unsupported mode pin level");
        return -EINVAL;
    }

    const int err = gpio_pin_configure_dt(&pin, flags);
    if (err != 0)
    {
        LOG_ERR("Failed to configure microstep mode pin: %d", err);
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

    // DRV8428 Table 7-2 microstep mode mapping (SLOSE54C, section 7.3.1).
    ModePinLevel m0Level = ModePinLevel::Low;
    ModePinLevel m1Level = ModePinLevel::Low;
    switch (mode)
    {
    case MicrostepMode::Full:
        m0Level = ModePinLevel::Low;
        m1Level = ModePinLevel::Low;
        break;
    case MicrostepMode::Half:
        m0Level = ModePinLevel::HiZ;
        m1Level = ModePinLevel::Low;
        break;
    case MicrostepMode::Quarter:
        m0Level = ModePinLevel::Low;
        m1Level = ModePinLevel::High;
        break;
    case MicrostepMode::Eighth:
        m0Level = ModePinLevel::High;
        m1Level = ModePinLevel::High;
        break;
    case MicrostepMode::Sixteenth:
        m0Level = ModePinLevel::HiZ;
        m1Level = ModePinLevel::High;
        break;
    case MicrostepMode::ThirtySecond:
        m0Level = ModePinLevel::Low;
        m1Level = ModePinLevel::HiZ;
        break;
    default:
        LOG_ERR("Unsupported DRV8428 microstep mode: %u", static_cast<unsigned int>(mode));
        return -ENOTSUP;
    }

    const int m0Err = configureModePin(mConfig.m0Pin, m0Level);
    if (m0Err != 0)
    {
        return m0Err;
    }

    return configureModePin(mConfig.m1Pin, m1Level);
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

    const int err = gpio_pin_interrupt_configure_dt(&mConfig.faultPin, GPIO_INT_EDGE_TO_ACTIVE);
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
        LOG_ERR("DRV8428 driver is not ready");
        return -ENODEV;
    }

    const int err = gpio_pin_interrupt_configure_dt(&mConfig.faultPin, GPIO_INT_DISABLE);
    if (err != 0)
    {
        LOG_ERR("Failed to disable DRV8428 fault IRQ: %d", err);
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
