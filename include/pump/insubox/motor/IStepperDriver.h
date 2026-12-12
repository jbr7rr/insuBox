#ifndef I_STEPPER_DRIVER_H
#define I_STEPPER_DRIVER_H

#include <cstdint>

enum class MicrostepMode : uint16_t
{
    Full,
    HalfNonCircular,
    Half,
    Quarter,
    Eighth,
    Sixteenth,
    ThirtySecond,
};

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

class IStepperDriverCallback
{
public:
    virtual ~IStepperDriverCallback() = default;
    virtual void onDriverFault() = 0;
};

class IStepperDriver
{
public:
    virtual ~IStepperDriver() = default;

    virtual int setMicrostep(MicrostepMode mode) = 0;
    virtual int setSleep(bool sleeping) = 0;
    virtual int setEnable(bool enabled) = 0;
    virtual int setVrefPwm(uint32_t periodNs, uint32_t pulseNs) = 0;
    virtual int setDirection(bool forward) = 0;

    // ISR-safe step pulse
    virtual int pulseStep() = 0;

    // Fault IRQ control
    virtual int enableFaultIrq() = 0;
    virtual int disableFaultIrq() = 0;
    virtual int isFaultActive(bool &faulted) const = 0;
};

#endif // I_STEPPER_DRIVER_H
