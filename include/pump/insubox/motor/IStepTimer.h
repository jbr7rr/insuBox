#ifndef I_STEP_TIMER_H
#define I_STEP_TIMER_H

#include <cstdint>

/**
 * @brief Hardware abstraction interface for an ISR-safe one-shot stepper pulse timer.
 */
class IStepTimer
{
public:
    /**
     * @brief Virtual destructor.
     */
    virtual ~IStepTimer() = default;

    /**
     * @brief Start the step timer and schedule the first tick after @p firstIntervalNs nanoseconds.
     *
     * @param firstIntervalNs Delay before the first step tick in nanoseconds.
     * @return 0 on success, or a negative `errno` code on failure.
     */
    virtual int start(uint32_t firstIntervalNs) = 0;

    /**
     * @brief Schedule the next step tick from ISR context after @p intervalNs nanoseconds.
     *
     * @param intervalNs Delay before the next step tick in nanoseconds.
     * @return 0 on success, or a negative `errno` code on failure.
     */
    virtual int scheduleNext(uint32_t intervalNs) = 0;

    /**
     * @brief Stop the step timer and cancel any pending step interrupt.
     *
     * @return 0 on success, or a negative `errno` code on failure.
     */
    virtual int stop() = 0;
};

#endif // I_STEP_TIMER_H
