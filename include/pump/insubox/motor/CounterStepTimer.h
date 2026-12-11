#ifndef COUNTER_STEP_TIMER_H
#define COUNTER_STEP_TIMER_H

#include <pump/insubox/motor/IStepTimer.h>
#include <zephyr/device.h>
#include <zephyr/drivers/counter.h>

#include <cstdint>

class CounterStepTimer : public IStepTimer
{
public:
    CounterStepTimer(const struct device *counterDev, IStepTimerCallback &callback);
    ~CounterStepTimer() override;

    bool isReady() const;

    int start(uint32_t firstIntervalNs) override;
    int scheduleNext(uint32_t intervalNs) override;
    int stop() override;

private:
    const struct device *mCounterDev = nullptr;
    IStepTimerCallback &mCallback;
    uint32_t mTimerFreqHz = 0U;
    uint32_t mTopValue = 0U;
    uint32_t mNextAlarmTicks = 0U;
    bool mReady = false;

    uint32_t nsToTicks(uint32_t intervalNs) const;
    uint32_t advanceTicks(uint32_t baseTicks, uint32_t deltaTicks) const;
    int armAbsoluteAlarm(uint32_t targetTicks);

    static void alarmHandler(const struct device *dev, uint8_t chanId, uint32_t ticks, void *userData);
};

#endif // COUNTER_STEP_TIMER_H
