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
 * @brief Low-level pin/PWM/timing/persistence HAL for Drv8426eDriver (enables native_sim unit testing).
 */
class IDrv8426eHal
{
public:
    using FaultIrqCallback = void (*)(void *ctx);

    /**
     * @brief Virtual destructor.
     */
    virtual ~IDrv8426eHal() = default;

    /**
     * @brief Initialize hardware peripherals into a safe idle state and register the fault IRQ callback.
     *
     * @param onFault ISR callback invoked when `nFAULT` asserts.
     * @param ctx Opaque pointer passed to @p onFault.
     * @return 0 on success, or a negative `errno` code on failure.
     */
    virtual int init(FaultIrqCallback onFault, void *ctx) = 0;

    /**
     * @brief Clean up callbacks and return hardware to a safe disabled state.
     */
    virtual void deinit() = 0;

    /**
     * @brief Set H-bridge A phase output (`APH`).
     *
     * @param high True to drive high, false to drive low.
     * @return 0 on success, or a negative `errno` code.
     */
    virtual int setAph(bool high) = 0;

    /**
     * @brief Set H-bridge A enable output (`AEN`).
     *
     * @param enabled True to enable bridge A, false to put it in Hi-Z.
     * @return 0 on success, or a negative `errno` code.
     */
    virtual int setAen(bool enabled) = 0;

    /**
     * @brief Set H-bridge B phase output (`BPH`).
     *
     * @param high True to drive high, false to drive low.
     * @return 0 on success, or a negative `errno` code.
     */
    virtual int setBph(bool high) = 0;

    /**
     * @brief Set H-bridge B enable output (`BEN`).
     *
     * @param enabled True to enable bridge B, false to put it in Hi-Z.
     * @return 0 on success, or a negative `errno` code.
     */
    virtual int setBen(bool enabled) = 0;

    /**
     * @brief Assert or deassert `nSLEEP` (`sleeping=true` pulls `nSLEEP` low).
     *
     * @param sleeping True to enter sleep mode, false to wake.
     * @return 0 on success, or a negative `errno` code.
     */
    virtual int setSleep(bool sleeping) = 0;

    /**
     * @brief Enable or disable the `V_AUX` 12 V motor boost rail (no-op if not wired).
     *
     * @param enabled True to enable `V_AUX`, false to disable.
     * @return 0 on success, or a negative `errno` code.
     */
    virtual int setVauxEnable(bool enabled) = 0;

    /**
     * @brief Configure the VREF PWM output.
     *
     * @param periodNs PWM period in nanoseconds.
     * @param pulseNs Active pulse width in nanoseconds.
     * @return 0 on success, or a negative `errno` code.
     */
    virtual int setVrefPwm(uint32_t periodNs, uint32_t pulseNs) = 0;

    /**
     * @brief Enable the hardware `nFAULT` interrupt.
     *
     * @return 0 on success, or a negative `errno` code.
     */
    virtual int enableFaultIrq() = 0;

    /**
     * @brief Disable the hardware `nFAULT` interrupt.
     *
     * @return 0 on success, or a negative `errno` code.
     */
    virtual int disableFaultIrq() = 0;

    /**
     * @brief Read the live hardware `nFAULT` pin state.
     *
     * @param faulted Output set to true when `nFAULT` is active (low).
     * @return 0 on success, or a negative `errno` code.
     */
    virtual int readFaultPin(bool &faulted) const = 0;

    /**
     * @brief Sleep for at least @p delayUs microseconds (thread context only).
     *
     * @param delayUs Minimum delay in microseconds.
     */
    virtual void sleepUs(uint32_t delayUs) = 0;

    /**
     * @brief Load the persisted 2-bit electrical phase (0..3) from non-volatile storage.
     *
     * @param phase Output phase value on success.
     * @return 0 if a valid phase was loaded, or a negative `errno` code if absent/failed.
     */
    virtual int loadPhase(uint8_t &phase) = 0;

    /**
     * @brief Persist the 2-bit electrical phase (0..3) to non-volatile storage.
     *
     * @param phase Phase index (0..3).
     * @return 0 on success, or a negative `errno` code.
     */
    virtual int savePhase(uint8_t phase) = 0;
};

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
     * @brief Construct a DRV8426E driver with an injected HAL (for unit testing).
     *
     * @param hal Hardware abstraction layer implementation.
     * @param onFault ISR callback invoked when `nFAULT` asserts.
     * @param ctx Opaque pointer passed to @p onFault.
     */
    Drv8426eDriver(IDrv8426eHal &hal, FaultHandler onFault, void *ctx);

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
    class ZephyrHal final : public IDrv8426eHal
    {
    public:
        explicit ZephyrHal(const Drv8426eConfig &config);

        int init(FaultIrqCallback onFault, void *ctx) override;
        void deinit() override;
        int setAph(bool high) override;
        int setAen(bool enabled) override;
        int setBph(bool high) override;
        int setBen(bool enabled) override;
        int setSleep(bool sleeping) override;
        int setVauxEnable(bool enabled) override;
        int setVrefPwm(uint32_t periodNs, uint32_t pulseNs) override;
        int enableFaultIrq() override;
        int disableFaultIrq() override;
        int readFaultPin(bool &faulted) const override;
        void sleepUs(uint32_t delayUs) override;
        int loadPhase(uint8_t &phase) override;
        int savePhase(uint8_t phase) override;

    private:
        struct FaultCallback
        {
            ZephyrHal *hal;
            struct gpio_callback cb;
        };

        const Drv8426eConfig mConfig;
        FaultIrqCallback mOnFault = nullptr;
        void *mFaultCtx = nullptr;
        FaultCallback mFaultCb = {};
        bool mInitialized = false;

        bool checkDevicesReady() const;
        static void faultIrqHandler(const struct device *port, struct gpio_callback *cb, gpio_port_pins_t pins);
    };

    ZephyrHal mOwnedHal;
    IDrv8426eHal &mHal;
    FaultHandler mOnFault = nullptr;
    void *mFaultCtx = nullptr;
    bool mReady = false;
    bool mAwake = false;
    bool mForward = true;
    uint8_t mPhase = 0U;
    uint8_t mPersistedPhase = 0U;
    std::atomic<bool> mFaultLatched{false};

    void initCommon();
    int applyPhasePins(uint8_t phase);
    void latchAndNotifyFault();
    static void halFaultAdapter(void *ctx);
};

#endif // DRV8426E_DRIVER_H
