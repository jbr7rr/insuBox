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

// -----------------------------------------------------------------------------
// Drv8426eDriver::ZephyrHal
// -----------------------------------------------------------------------------

Drv8426eDriver::ZephyrHal::ZephyrHal(const Drv8426eConfig &config) : mConfig(config) {}

bool Drv8426eDriver::ZephyrHal::checkDevicesReady() const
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

int Drv8426eDriver::ZephyrHal::init(FaultIrqCallback onFault, void *ctx)
{
    if (onFault == nullptr || !checkDevicesReady())
    {
        return -ENODEV;
    }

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

    mOnFault = onFault;
    mFaultCtx = ctx;
    mFaultCb.hal = this;
    gpio_init_callback(&mFaultCb.cb, faultIrqHandler, BIT(mConfig.faultPin.pin));
    err = gpio_add_callback_dt(&mConfig.faultPin, &mFaultCb.cb);
    if (err != 0)
    {
        LOG_ERR("Failed to register DRV8426E fault GPIO callback: %d", err);
        return err;
    }

    mInitialized = true;
    return 0;
}

void Drv8426eDriver::ZephyrHal::deinit()
{
    if (!mInitialized)
    {
        return;
    }
    (void)disableFaultIrq();
    (void)gpio_remove_callback_dt(&mConfig.faultPin, &mFaultCb.cb);
    const uint32_t periodNs = (mConfig.vrefPwm.period > 0U) ? mConfig.vrefPwm.period : DEFAULT_VREF_PERIOD_NS;
    (void)setVrefPwm(periodNs, 0U);
    mInitialized = false;
}

int Drv8426eDriver::ZephyrHal::setAph(bool high)
{
    return setGpioDt(mConfig.aphPin, high, "APH");
}

int Drv8426eDriver::ZephyrHal::setAen(bool enabled)
{
    return setGpioDt(mConfig.aenPin, enabled, "AEN");
}

int Drv8426eDriver::ZephyrHal::setBph(bool high)
{
    return setGpioDt(mConfig.bphPin, high, "BPH");
}

int Drv8426eDriver::ZephyrHal::setBen(bool enabled)
{
    return setGpioDt(mConfig.benPin, enabled, "BEN");
}

int Drv8426eDriver::ZephyrHal::setSleep(bool sleeping)
{
    return setGpioDt(mConfig.sleepPin, sleeping, "nSLEEP");
}

int Drv8426eDriver::ZephyrHal::setVauxEnable(bool enabled)
{
    if (mConfig.vauxEnablePin.port == nullptr)
    {
        return 0;
    }
    return setGpioDt(mConfig.vauxEnablePin, enabled, "EN_V_AUX");
}

int Drv8426eDriver::ZephyrHal::setVrefPwm(uint32_t periodNs, uint32_t pulseNs)
{
    return pwm_set_dt(&mConfig.vrefPwm, periodNs, pulseNs);
}

int Drv8426eDriver::ZephyrHal::enableFaultIrq()
{
    return gpio_pin_interrupt_configure_dt(&mConfig.faultPin, GPIO_INT_LEVEL_ACTIVE);
}

int Drv8426eDriver::ZephyrHal::disableFaultIrq()
{
    return gpio_pin_interrupt_configure_dt(&mConfig.faultPin, GPIO_INT_DISABLE);
}

int Drv8426eDriver::ZephyrHal::readFaultPin(bool &faulted) const
{
    const int pinVal = gpio_pin_get_dt(&mConfig.faultPin);
    if (pinVal < 0)
    {
        return pinVal;
    }
    faulted = (pinVal > 0);
    return 0;
}

void Drv8426eDriver::ZephyrHal::sleepUs(uint32_t delayUs)
{
    if (delayUs == 0U)
    {
        return;
    }
    (void)k_usleep(static_cast<int32_t>(delayUs));
}

int Drv8426eDriver::ZephyrHal::loadPhase(uint8_t &phase)
{
    const int subsysErr = settings_subsys_init();
    if (subsysErr != 0)
    {
        return subsysErr;
    }

    PhaseLoadContext ctx{};
    const int loadErr = settings_load_subtree_direct(SETTINGS_SUB_KEY, phaseLoadCb, &ctx);
    if (loadErr != 0)
    {
        return loadErr;
    }
    if (!ctx.found)
    {
        return -ENOENT;
    }

    phase = ctx.phase & PHASE_MASK;
    return 0;
}

int Drv8426eDriver::ZephyrHal::savePhase(uint8_t phase)
{
    const uint8_t masked = phase & PHASE_MASK;
    return settings_save_one(SETTINGS_PHASE_FULL_KEY, &masked, sizeof(masked));
}

void Drv8426eDriver::ZephyrHal::faultIrqHandler(const struct device *port, struct gpio_callback *cb,
                                                gpio_port_pins_t pins)
{
    (void)pins;
    if (port == nullptr || cb == nullptr)
    {
        return;
    }

    FaultCallback *wrapper = CONTAINER_OF(cb, FaultCallback, cb);
    if (wrapper->hal != nullptr && wrapper->hal->mOnFault != nullptr)
    {
        wrapper->hal->mOnFault(wrapper->hal->mFaultCtx);
    }
}

// -----------------------------------------------------------------------------
// Drv8426eDriver
// -----------------------------------------------------------------------------

Drv8426eDriver::Drv8426eDriver(const Drv8426eConfig &config, FaultHandler onFault, void *ctx)
    : mOwnedHal(config), mHal(mOwnedHal), mOnFault(onFault), mFaultCtx(ctx)
{
    initCommon();
}

Drv8426eDriver::Drv8426eDriver(IDrv8426eHal &hal, FaultHandler onFault, void *ctx)
    : mOwnedHal(Drv8426eConfig{}), mHal(hal), mOnFault(onFault), mFaultCtx(ctx)
{
    initCommon();
}

Drv8426eDriver::~Drv8426eDriver()
{
    if (!mReady)
    {
        return;
    }

    (void)disableFaultIrq();
    (void)setEnable(false);
    (void)setSleep(true);
    (void)setVrefPwm(DEFAULT_VREF_PERIOD_NS, 0U);
    mHal.deinit();
    mReady = false;
}

void Drv8426eDriver::initCommon()
{
    if (mOnFault == nullptr)
    {
        LOG_ERR("DRV8426E fault callback is null");
        return;
    }

    const int initErr = mHal.init(halFaultAdapter, this);
    if (initErr != 0)
    {
        LOG_ERR("Failed to initialize DRV8426E HAL: %d", initErr);
        return;
    }

    uint8_t loadedPhase = 0U;
    const int phaseErr = mHal.loadPhase(loadedPhase);
    if (phaseErr == 0)
    {
        mPhase = loadedPhase & PHASE_MASK;
        mPersistedPhase = mPhase;
    }
    else
    {
        mPhase = 0U;
        mPersistedPhase = 0U;
    }

    mReady = true;
}

int Drv8426eDriver::applyPhasePins(uint8_t phase)
{
    const uint8_t idx = phase & PHASE_MASK;
    int err = mHal.setAph(GRAY_APH[idx]);
    if (err != 0)
    {
        return err;
    }
    return mHal.setBph(GRAY_BPH[idx]);
}

void Drv8426eDriver::latchAndNotifyFault()
{
    const bool wasLatched = mFaultLatched.exchange(true, std::memory_order_acq_rel);
    if (!wasLatched && mOnFault != nullptr)
    {
        mOnFault(mFaultCtx);
    }
}

void Drv8426eDriver::halFaultAdapter(void *ctx)
{
    if (ctx == nullptr)
    {
        return;
    }
    static_cast<Drv8426eDriver *>(ctx)->latchAndNotifyFault();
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
        int err = mHal.setVauxEnable(true);
        if (err != 0)
        {
            LOG_ERR("Failed to enable V_AUX before DRV8426E wake: %d", err);
            return err;
        }
        mHal.sleepUs(VAUX_SETTLE_TIME_US);

        err = mHal.setSleep(false);
        if (err != 0)
        {
            LOG_ERR("Failed to wake DRV8426E (nSLEEP=1): %d", err);
            (void)mHal.setVauxEnable(false);
            return err;
        }
        mHal.sleepUs(WAKE_TIME_US);
        mAwake = true;
        return 0;
    }

    // Sleep sequence: check and latch nFAULT *before* asserting nSLEEP = 0, because
    // pulling nSLEEP low clears latched OCP/OTSD/UVLO faults inside DRV8426E.
    if (mAwake)
    {
        bool faultActive = false;
        const int readErr = mHal.readFaultPin(faultActive);
        if (readErr == 0 && faultActive)
        {
            LOG_ERR("DRV8426E nFAULT active prior to sleep; latching fault before nSLEEP=0");
            latchAndNotifyFault();
        }
        else if (readErr != 0)
        {
            LOG_ERR("Failed to sample DRV8426E nFAULT prior to sleep: %d", readErr);
        }
    }

    (void)mHal.setAen(false);
    (void)mHal.setBen(false);

    const int sleepErr = mHal.setSleep(true);
    // Always cut V_AUX after nSLEEP is asserted low (drv8426e.pdf §6.1).
    const int vauxErr = mHal.setVauxEnable(false);
    mAwake = false;

    if (mPhase != mPersistedPhase)
    {
        const int saveErr = mHal.savePhase(mPhase);
        if (saveErr == 0)
        {
            mPersistedPhase = mPhase;
        }
        else
        {
            LOG_WRN("Failed to persist DRV8426E phase %u: %d", mPhase, saveErr);
        }
    }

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
        const int aenErr = mHal.setAen(false);
        const int benErr = mHal.setBen(false);
        return (aenErr != 0) ? aenErr : benErr;
    }

    // Drive persisted electrical phase onto APH/BPH before enabling H-bridges
    // so the rotor energizes directly on its last detent without slip.
    int err = applyPhasePins(mPhase);
    if (err != 0)
    {
        return err;
    }

    err = mHal.setAen(true);
    if (err != 0)
    {
        return err;
    }
    err = mHal.setBen(true);
    if (err != 0)
    {
        (void)mHal.setAen(false);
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
    return mHal.setVrefPwm(periodNs, pulseNs);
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
    const int err = (GRAY_APH[nextPhase] != GRAY_APH[prevPhase]) ? mHal.setAph(GRAY_APH[nextPhase])
                                                                 : mHal.setBph(GRAY_BPH[nextPhase]);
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
    return mHal.enableFaultIrq();
}

int Drv8426eDriver::disableFaultIrq()
{
    if (!mReady)
    {
        return -ENODEV;
    }
    return mHal.disableFaultIrq();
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

    return mHal.readFaultPin(faulted);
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
