#ifndef I_STEPPER_DRIVER_H
#define I_STEPPER_DRIVER_H

#include <cstdint>

enum class MicrostepMode : uint16_t
{
    Full = 1,
    Half = 2,
    Quarter = 4,
    Eighth = 8,
    Sixteenth = 16,
    ThirtySecond = 32,
};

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
