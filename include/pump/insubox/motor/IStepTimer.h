#ifndef I_STEP_TIMER_H
#define I_STEP_TIMER_H

#include <cstdint>

class IStepTimer
{
public:
    virtual ~IStepTimer() = default;

    // ISR-safe timing primitives
    virtual int start(uint32_t firstIntervalNs) = 0;
    virtual int scheduleNext(uint32_t intervalNs) = 0;
    virtual int stop() = 0;
};

#endif // I_STEP_TIMER_H
