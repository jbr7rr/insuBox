#include "Drv8426eDriver.h"

#include <cstring>
#include <errno.h>
#include <zephyr/kernel.h>
#include <zephyr/settings/settings.h>

#define LOG_LEVEL LOG_LEVEL_DBG
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_drv8426e);

namespace
{
    // 2-bit Gray code for full-step PH/EN commutation (AEN = BEN = 1):
    // 0: (0,0) -> 1: (0,1) -> 2: (1,1) -> 3: (1,0) -> 0: (0,0).
    // Exactly one phase GPIO changes on every step transition.
    constexpr bool GRAY_APH[4] = {false, false, true, true};
    constexpr bool GRAY_BPH[4] = {false, true, true, false};
    constexpr uint8_t PHASE_MASK = 0x03U;

    constexpr char SETTINGS_SUB_KEY[] = "ib";
    constexpr char SETTINGS_PHASE_KEY[] = "phase";
    constexpr char SETTINGS_PHASE_FULL_KEY[] = "ib/phase";

    struct PhaseLoadContext
    {
        uint8_t phase = 0U;
        bool found = false;
    };

    int phaseLoadCb(const char *key, size_t len, settings_read_cb readCb, void *cbArg, void *param)
    {
        if (key == nullptr || readCb == nullptr || param == nullptr)
        {
            return -EINVAL;
        }
        if (strcmp(key, SETTINGS_PHASE_KEY) != 0)
        {
            return 0;
        }
        if (len != sizeof(uint8_t))
        {
            LOG_WRN("Ignoring DRV8426E phase setting with unexpected size: %zu", len);
            return 0;
        }

        uint8_t storedPhase = 0U;
        const ssize_t readLen = readCb(cbArg, &storedPhase, sizeof(storedPhase));
        if (readLen != static_cast<ssize_t>(sizeof(storedPhase)))
        {
            return -EIO;
        }
        if (storedPhase > PHASE_MASK)
        {
            LOG_WRN("Ignoring out-of-range DRV8426E phase setting: %u", storedPhase);
            return 0;
        }

        auto *ctx = static_cast<PhaseLoadContext *>(param);
        ctx->phase = storedPhase;
        ctx->found = true;
        return 0;
    }

    int setGpioDt(const struct gpio_dt_spec &pin, bool active, const char *name)
    {
        const int err = gpio_pin_set_dt(&pin, active ? 1 : 0);
        if (err != 0)
        {
            LOG_ERR("Failed to set DRV8426E %s=%d: %d", name, active ? 1 : 0, err);
        }
        return err;
    }
} // namespace

Drv8426eDriver::Drv8426eDriver(const Drv8426eConfig &config, FaultHandler onFault, void *ctx)
    : mConfig(config), mOnFault(onFault), mFaultCtx(ctx)
{
    if (mOnFault == nullptr || !checkDevicesReady())
    {
        LOG_ERR("DRV8426E callback is null or GPIO/PWM devices are not ready");
        return;
    }

    const int idleErr = configureSafeIdleState();
    if (idleErr != 0)
    {
        LOG_ERR("Failed to configure DRV8426E safe idle state: %d", idleErr);
        return;
    }

    mFaultCb.driver = this;
    gpio_init_callback(&mFaultCb.cb, faultIrqHandler, BIT(mConfig.faultPin.pin));
    const int cbErr = gpio_add_callback_dt(&mConfig.faultPin, &mFaultCb.cb);
    if (cbErr != 0)
    {
        LOG_ERR("Failed to register DRV8426E fault GPIO callback: %d", cbErr);
        return;
    }

    loadPersistedPhase();
    mReady = true;
}

Drv8426eDriver::~Drv8426eDriver()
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

bool Drv8426eDriver::checkDevicesReady() const
{
    const struct gpio_dt_spec *const requiredPins[] = {
        &mConfig.aphPin, &mConfig.aenPin, &mConfig.bphPin, &mConfig.benPin, &mConfig.sleepPin, &mConfig.faultPin,
    };
    for (const struct gpio_dt_spec *pin : requiredPins)
    {
        if (!gpio_is_ready_dt(pin))
        {
            LOG_ERR("DRV8426E GPIO port not ready (pin %u)", pin->pin);
            return false;
        }
    }

    if (mConfig.vauxEnablePin.port != nullptr && !gpio_is_ready_dt(&mConfig.vauxEnablePin))
    {
        LOG_ERR("DRV8426E V_AUX enable GPIO port not ready (pin %u)", mConfig.vauxEnablePin.pin);
        return false;
    }

    if (!pwm_is_ready_dt(&mConfig.vrefPwm))
    {
        LOG_ERR("DRV8426E VREF PWM device not ready");
        return false;
    }

    return true;
}

int Drv8426eDriver::configureSafeIdleState()
{
    int err = gpio_pin_configure_dt(&mConfig.faultPin, GPIO_INPUT);
    if (err != 0)
    {
        LOG_ERR("Failed to configure DRV8426E FAULT pin: %d", err);
        return err;
    }

    err = gpio_pin_interrupt_configure_dt(&mConfig.faultPin, GPIO_INT_DISABLE);
    if (err != 0)
    {
        LOG_ERR("Failed to disable DRV8426E FAULT IRQ during init: %d", err);
        return err;
    }

    struct PinInit
    {
        const struct gpio_dt_spec *spec;
        gpio_flags_t flags;
    };
    const PinInit outputPins[] = {
        {&mConfig.aenPin, GPIO_OUTPUT_INACTIVE}, {&mConfig.benPin, GPIO_OUTPUT_INACTIVE},
        {&mConfig.aphPin, GPIO_OUTPUT_INACTIVE}, {&mConfig.bphPin, GPIO_OUTPUT_INACTIVE},
        {&mConfig.sleepPin, GPIO_OUTPUT_ACTIVE},
    };
    for (const PinInit &pin : outputPins)
    {
        err = gpio_pin_configure_dt(pin.spec, pin.flags);
        if (err != 0)
        {
            LOG_ERR("Failed to configure DRV8426E output pin: %d", err);
            return err;
        }
    }

    if (mConfig.vauxEnablePin.port != nullptr)
    {
        err = gpio_pin_configure_dt(&mConfig.vauxEnablePin, GPIO_OUTPUT_INACTIVE);
        if (err != 0)
        {
            LOG_ERR("Failed to configure DRV8426E V_AUX enable pin: %d", err);
            return err;
        }
    }

    const uint32_t periodNs = (mConfig.vrefPwm.period > 0U) ? mConfig.vrefPwm.period : DEFAULT_VREF_PERIOD_NS;
    err = pwm_set_dt(&mConfig.vrefPwm, periodNs, 0U);
    if (err != 0)
    {
        LOG_ERR("Failed to zero DRV8426E VREF PWM during init: %d", err);
        return err;
    }

    return 0;
}

void Drv8426eDriver::loadPersistedPhase()
{
    mPhase = 0U;
    mPersistedPhase = 0U;
    if (settings_subsys_init() != 0)
    {
        return;
    }

    PhaseLoadContext ctx{};
    const int loadErr = settings_load_subtree_direct(SETTINGS_SUB_KEY, phaseLoadCb, &ctx);
    if (loadErr != 0)
    {
        LOG_ERR("Failed to read all motor settings: %d", loadErr);
    }
    if (ctx.found) // Also when the read error was in another entry
    {
        mPhase = ctx.phase & PHASE_MASK;
        mPersistedPhase = mPhase;
    }
}

void Drv8426eDriver::savePersistedPhaseIfChanged()
{
    if (mPhase == mPersistedPhase)
    {
        return;
    }
    const uint8_t masked = mPhase & PHASE_MASK;
    const int saveErr = settings_save_one(SETTINGS_PHASE_FULL_KEY, &masked, sizeof(masked));
    if (saveErr == 0)
    {
        mPersistedPhase = masked;
    }
    else
    {
        LOG_WRN("Failed to persist DRV8426E phase %u: %d", masked, saveErr);
    }
}

int Drv8426eDriver::applyPhasePins(uint8_t phase)
{
    const uint8_t idx = phase & PHASE_MASK;
    const int aphErr = setGpioDt(mConfig.aphPin, GRAY_APH[idx], "APH");
    if (aphErr != 0)
    {
        return aphErr;
    }
    return setGpioDt(mConfig.bphPin, GRAY_BPH[idx], "BPH");
}

int Drv8426eDriver::setVauxEnable(bool enabled)
{
    if (mConfig.vauxEnablePin.port == nullptr)
    {
        return 0;
    }
    return setGpioDt(mConfig.vauxEnablePin, enabled, "EN_V_AUX");
}

void Drv8426eDriver::latchAndNotifyFault()
{
    const bool wasLatched = mFaultLatched.exchange(true, std::memory_order_acq_rel);
    if (!wasLatched && mOnFault != nullptr)
    {
        mOnFault(mFaultCtx);
    }
}

void Drv8426eDriver::faultIrqHandler(const struct device *port, struct gpio_callback *cb, gpio_port_pins_t pins)
{
    (void)pins;
    if (port == nullptr || cb == nullptr)
    {
        return;
    }

    FaultCallback *wrapper = CONTAINER_OF(cb, FaultCallback, cb);
    if (wrapper->driver != nullptr)
    {
        wrapper->driver->latchAndNotifyFault();
    }
}

int Drv8426eDriver::setMicrostep(MicrostepMode mode)
{
    if (!mReady)
    {
        return -ENODEV;
    }
    if (mode != MicrostepMode::Full)
    {
        LOG_ERR("DRV8426E PH/EN driver supports Full-step mode only (requested %u)", static_cast<unsigned int>(mode));
        return -ENOTSUP;
    }
    return 0;
}

int Drv8426eDriver::setSleep(bool sleeping)
{
    if (!mReady)
    {
        return -ENODEV;
    }

    if (!sleeping)
    {
        // Power sequence (drv8426e.pdf §6.1): V_AUX must be up before nSLEEP goes high.
        int err = setVauxEnable(true);
        if (err != 0)
        {
            return err;
        }
        (void)k_usleep(static_cast<int32_t>(VAUX_SETTLE_TIME_US));

        err = setGpioDt(mConfig.sleepPin, false, "nSLEEP");
        if (err != 0)
        {
            (void)setVauxEnable(false);
            return err;
        }
        (void)k_usleep(static_cast<int32_t>(WAKE_TIME_US));
        mAwake = true;
        return 0;
    }

    // Sleep sequence: sample and latch nFAULT *before* asserting nSLEEP = 0, because
    // pulling nSLEEP low clears latched OCP/OTSD/UVLO faults inside DRV8426E.
    if (mAwake)
    {
        const int faultVal = gpio_pin_get_dt(&mConfig.faultPin);
        if (faultVal > 0)
        {
            LOG_ERR("DRV8426E nFAULT active prior to sleep; latching fault before nSLEEP=0");
            latchAndNotifyFault();
        }
        else if (faultVal < 0)
        {
            LOG_ERR("Failed to sample DRV8426E nFAULT prior to sleep: %d", faultVal);
        }
    }

    (void)setGpioDt(mConfig.aenPin, false, "AEN");
    (void)setGpioDt(mConfig.benPin, false, "BEN");

    const int sleepErr = setGpioDt(mConfig.sleepPin, true, "nSLEEP");
    const int vauxErr = setVauxEnable(false);
    mAwake = false;

    savePersistedPhaseIfChanged();
    return (sleepErr != 0) ? sleepErr : vauxErr;
}

int Drv8426eDriver::setEnable(bool enabled)
{
    if (!mReady)
    {
        return -ENODEV;
    }

    if (!enabled)
    {
        const int aenErr = setGpioDt(mConfig.aenPin, false, "AEN");
        const int benErr = setGpioDt(mConfig.benPin, false, "BEN");
        return (aenErr != 0) ? aenErr : benErr;
    }

    int err = applyPhasePins(mPhase);
    if (err != 0)
    {
        return err;
    }

    err = setGpioDt(mConfig.aenPin, true, "AEN");
    if (err != 0)
    {
        return err;
    }
    err = setGpioDt(mConfig.benPin, true, "BEN");
    if (err != 0)
    {
        (void)setGpioDt(mConfig.aenPin, false, "AEN");
        return err;
    }
    return 0;
}

int Drv8426eDriver::setVrefPwm(uint32_t periodNs, uint32_t pulseNs)
{
    if (!mReady)
    {
        return -ENODEV;
    }
    if (periodNs == 0U || pulseNs > periodNs)
    {
        LOG_ERR("Invalid VREF PWM parameters: period=%u ns, pulse=%u ns", periodNs, pulseNs);
        return -EINVAL;
    }
    return pwm_set_dt(&mConfig.vrefPwm, periodNs, pulseNs);
}

int Drv8426eDriver::setDirection(bool forward)
{
    if (!mReady)
    {
        return -ENODEV;
    }
    mForward = forward;
    return 0;
}

int Drv8426eDriver::pulseStep()
{
    if (!mReady)
    {
        return -ENODEV;
    }

    const uint8_t prevPhase = mPhase;
    const uint8_t nextPhase = static_cast<uint8_t>((prevPhase + (mForward ? 1U : 3U)) & PHASE_MASK);
    const int err = (GRAY_APH[nextPhase] != GRAY_APH[prevPhase])
                        ? setGpioDt(mConfig.aphPin, GRAY_APH[nextPhase], "APH")
                        : setGpioDt(mConfig.bphPin, GRAY_BPH[nextPhase], "BPH");
    if (err != 0)
    {
        return err;
    }

    mPhase = nextPhase;
    return 0;
}

int Drv8426eDriver::enableFaultIrq()
{
    if (!mReady)
    {
        return -ENODEV;
    }
    return gpio_pin_interrupt_configure_dt(&mConfig.faultPin, GPIO_INT_LEVEL_ACTIVE);
}

int Drv8426eDriver::disableFaultIrq()
{
    if (!mReady)
    {
        return -ENODEV;
    }
    return gpio_pin_interrupt_configure_dt(&mConfig.faultPin, GPIO_INT_DISABLE);
}

int Drv8426eDriver::isFaultActive(bool &faulted) const
{
    if (!mReady)
    {
        return -ENODEV;
    }

    if (mFaultLatched.load(std::memory_order_acquire))
    {
        faulted = true;
        return 0;
    }

    const int pinVal = gpio_pin_get_dt(&mConfig.faultPin);
    if (pinVal < 0)
    {
        LOG_ERR("Failed to read DRV8426E fault pin: %d", pinVal);
        return pinVal;
    }
    faulted = (pinVal > 0);
    return 0;
}

uint32_t Drv8426eDriver::stepAlignment() const
{
    return 1U;
}

uint32_t Drv8426eDriver::ratedVrefDutyPerMille() const
{
    return RATED_VREF_DUTY_PER_MILLE;
}

bool Drv8426eDriver::hasLatchedFault() const
{
    return mFaultLatched.load(std::memory_order_acquire);
}

void Drv8426eDriver::clearLatchedFault()
{
    mFaultLatched.store(false, std::memory_order_release);
}

uint8_t Drv8426eDriver::currentPhase() const
{
    return mPhase;
}
