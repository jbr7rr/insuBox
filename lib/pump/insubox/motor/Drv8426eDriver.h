#ifndef DRV8426E_DRIVER_H
#define DRV8426E_DRIVER_H

#include <pump/insubox/motor/IStepperDriver.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/pwm.h>

#include <atomic>
#include <cstdint>

struct Drv8426eConfig
{
    struct gpio_dt_spec aphPin;
    struct gpio_dt_spec aenPin;
    struct gpio_dt_spec bphPin;
    struct gpio_dt_spec benPin;
    struct gpio_dt_spec sleepPin;
    struct gpio_dt_spec faultPin;
    struct gpio_dt_spec vauxEnablePin;
    struct pwm_dt_spec vrefPwm;
};

#define DRV8426E_DT_CONFIG_GET(node_id)                                                                                \
    Drv8426eConfig                                                                                                     \
    {                                                                                                                  \
        GPIO_DT_SPEC_GET(node_id, aph_gpios), GPIO_DT_SPEC_GET(node_id, aen_gpios),                                    \
            GPIO_DT_SPEC_GET(node_id, bph_gpios), GPIO_DT_SPEC_GET(node_id, ben_gpios),                                \
            GPIO_DT_SPEC_GET(node_id, sleep_gpios), GPIO_DT_SPEC_GET(node_id, fault_gpios),                            \
            GPIO_DT_SPEC_GET_OR(node_id, vaux_enable_gpios, {0}), PWM_DT_SPEC_GET(node_id),                            \
    }

/**
 * @brief TI DRV8426E PH/EN stepper driver supporting single-full-step sleep/wake with persisted 2-bit phase.
 */
class Drv8426eDriver : public IStepperDriver
{
public:
    using FaultHandler = void (*)(void *ctx);

    // DRV8426E datasheet (SLOSB28, §6.6): t_WAKE <= 1.2 ms after nSLEEP rising edge.
    static constexpr uint32_t WAKE_TIME_US = 1200U;
    // TPS61378L-Q1 soft-start + 12 V rail settle margin before nSLEEP may go high (drv8426e.pdf §6.1).
    static constexpr uint32_t VAUX_SETTLE_TIME_US = 5000U;
    // DRV8426E: K_V = 2.2 V/A, R5 = 33 kOhm / R4 = 10 kOhm divider (V_max = 0.7674 V).
    // 160 mA rated -> VREF = 0.352 V -> 45.9% duty (459 per-mille); 150% (240 mA) -> 68.85%.
    static constexpr uint32_t RATED_VREF_DUTY_PER_MILLE = 459U;
    static constexpr uint32_t DEFAULT_VREF_PERIOD_NS = 10000U;

    /**
     * @brief Construct a DRV8426E driver bound to Zephyr Devicetree GPIO/PWM specs.
     *
     * @param config Devicetree GPIO and PWM configuration.
     * @param onFault ISR callback invoked when `nFAULT` asserts.
     * @param ctx Opaque pointer passed to @p onFault.
     */
    Drv8426eDriver(const Drv8426eConfig &config, FaultHandler onFault, void *ctx);

    /**
     * @brief Destroy the driver and place hardware in a safe disabled state.
     */
    ~Drv8426eDriver() override;

    int setMicrostep(MicrostepMode mode) override;
    int setSleep(bool sleeping) override;
    int setEnable(bool enabled) override;
    int setVrefPwm(uint32_t periodNs, uint32_t pulseNs) override;
    int setDirection(bool forward) override;
    int pulseStep() override;
    int enableFaultIrq() override;
    int disableFaultIrq() override;
    int isFaultActive(bool &faulted) const override;
    uint32_t stepAlignment() const override;
    uint32_t ratedVrefDutyPerMille() const override;
    bool hasLatchedFault() const override;
    void clearLatchedFault() override;

    /**
     * @brief Return the current 2-bit Gray-code electrical phase index (0..3).
     *
     * @return Electrical phase index in range 0..3.
     */
    uint8_t currentPhase() const;

private:
    struct FaultCallback
    {
        Drv8426eDriver *driver;
        struct gpio_callback cb;
    };

    const Drv8426eConfig mConfig;
    FaultHandler mOnFault = nullptr;
    void *mFaultCtx = nullptr;
    FaultCallback mFaultCb = {};
    bool mReady = false;
    bool mAwake = false;
    bool mForward = true;
    uint8_t mPhase = 0U;
    uint8_t mPersistedPhase = 0U;
    std::atomic<bool> mFaultLatched{false};

    bool checkDevicesReady() const;
    int configureSafeIdleState();
    int applyPhasePins(uint8_t phase);
    int setVauxEnable(bool enabled);
    void loadPersistedPhase();
    void savePersistedPhaseIfChanged();
    void latchAndNotifyFault();

    static void faultIrqHandler(const struct device *port, struct gpio_callback *cb, gpio_port_pins_t pins);
};

#endif // DRV8426E_DRIVER_H
