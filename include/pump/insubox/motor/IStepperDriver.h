#ifndef I_STEPPER_DRIVER_H
#define I_STEPPER_DRIVER_H

#include <cstdint>

enum class MicrostepMode : uint8_t
{
    Full,
    HalfNonCircular,
    Half,
    Quarter,
    Eighth,
    Sixteenth,
    ThirtySecond,
};

/**
 * @brief Return the microstepping divisor corresponding to a `MicrostepMode`.
 *
 * @param mode Microstepping mode enum value.
 * @return Divisor (1..32), or 0 for an unknown mode.
 */
constexpr uint32_t microstepDivisor(MicrostepMode mode)
{
    switch (mode)
    {
    case MicrostepMode::Full:
        return 1U;
    case MicrostepMode::HalfNonCircular:
    case MicrostepMode::Half:
        return 2U;
    case MicrostepMode::Quarter:
        return 4U;
    case MicrostepMode::Eighth:
        return 8U;
    case MicrostepMode::Sixteenth:
        return 16U;
    case MicrostepMode::ThirtySecond:
        return 32U;
    default:
        return 0U;
    }
}

/**
 * @brief Hardware abstraction interface for a stepper motor driver IC.
 */
class IStepperDriver
{
public:
    /**
     * @brief Virtual destructor.
     */
    virtual ~IStepperDriver() = default;

    /**
     * @brief Configure the driver microstepping resolution.
     *
     * @param mode Target `MicrostepMode`.
     * @return 0 on success, or a negative `errno` code on failure.
     */
    virtual int setMicrostep(MicrostepMode mode) = 0;

    /**
     * @brief Enter or exit driver low-power sleep mode (`nSLEEP`).
     *
     * @param sleeping True to assert sleep (power down outputs), false to wake driver.
     * @return 0 on success, or a negative `errno` code on failure.
     */
    virtual int setSleep(bool sleeping) = 0;

    /**
     * @brief Enable or disable the driver H-bridge outputs.
     *
     * @param enabled True to enable outputs, false to disable.
     * @return 0 on success, or a negative `errno` code on failure.
     */
    virtual int setEnable(bool enabled) = 0;

    /**
     * @brief Configure the current-regulation VREF PWM signal.
     *
     * @param periodNs PWM period in nanoseconds.
     * @param pulseNs PWM active pulse width in nanoseconds.
     * @return 0 on success, or a negative `errno` code on failure.
     */
    virtual int setVrefPwm(uint32_t periodNs, uint32_t pulseNs) = 0;

    /**
     * @brief Set the motor rotation direction.
     *
     * @param forward True to advance the plunger (deliver), false to retract.
     * @return 0 on success, or a negative `errno` code on failure.
     */
    virtual int setDirection(bool forward) = 0;

    /**
     * @brief Emit a single ISR-safe step pulse to advance the motor by one step.
     *
     * @return 0 on success, or a negative `errno` code on failure.
     */
    virtual int pulseStep() = 0;

    /**
     * @brief Enable the hardware `nFAULT` interrupt callback.
     *
     * @return 0 on success, or a negative `errno` code on failure.
     */
    virtual int enableFaultIrq() = 0;

    /**
     * @brief Disable the hardware `nFAULT` interrupt callback.
     *
     * @return 0 on success, or a negative `errno` code on failure.
     */
    virtual int disableFaultIrq() = 0;

    /**
     * @brief Read the current state of the hardware `nFAULT` pin.
     *
     * @param faulted Output parameter set to true if a driver fault is active.
     * @return 0 on success, or a negative `errno` code on failure.
     */
    virtual int isFaultActive(bool &faulted) const = 0;

    /**
     * @brief Return the required full-step alignment multiple for sleep/wake phase preservation.
     *
     * @details STEP/DIR drivers that reset their internal indexer on sleep (e.g. DRV8428) require
     * 4-step alignment, whereas PH/EN drivers with MCU-owned persisted phase (e.g. DRV8426E) support
     * single-full-step (1) alignment.
     *
     * @return Positive step alignment divisor (default 4).
     */
    virtual uint32_t stepAlignment() const
    {
        return 4U;
    }

    /**
     * @brief Return the 100%-rated VREF PWM duty cycle in per-mille (0..1000).
     *
     * @details Defaults to 410 (41.0%) for DRV8428; DRV8426E overrides to 459 (45.9%).
     *
     * @return Rated VREF PWM duty cycle in per-mille.
     */
    virtual uint32_t ratedVrefDutyPerMille() const
    {
        return 410U;
    }

    /**
     * @brief Return whether a hardware driver fault has been latched across sleep transitions.
     *
     * @return True if a fault was latched and has not yet been explicitly cleared.
     */
    virtual bool hasLatchedFault() const
    {
        return false;
    }

    /**
     * @brief Clear any driver fault latched before entering sleep mode.
     */
    virtual void clearLatchedFault() {}
};

#endif // I_STEPPER_DRIVER_H
