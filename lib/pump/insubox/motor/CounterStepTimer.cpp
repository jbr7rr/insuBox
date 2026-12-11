#include <pump/insubox/motor/CounterStepTimer.h>

#include <errno.h>
#include <limits>

#define LOG_LEVEL LOG_LEVEL_DBG
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_step_timer);

namespace
{
    constexpr uint8_t ALARM_CHANNEL_ID = 0U;
    constexpr uint64_t NS_PER_SECOND = 1000000000ULL;
    constexpr uint32_t GUARD_PERIOD_DIVISOR = 4U;
} // namespace

CounterStepTimer::CounterStepTimer(const struct device *counterDev, IStepTimerCallback &callback)
    : mCounterDev(counterDev), mCallback(callback)
{
    if (mCounterDev == nullptr || !device_is_ready(mCounterDev))
    {
        LOG_ERR("Counter device is null or not ready");
        return;
    }

    // Halt counter immediately (ESP32 counter driver leaves timer running after init).
    const int cancelErr = counter_cancel_channel_alarm(mCounterDev, ALARM_CHANNEL_ID);
    if (cancelErr != 0)
    {
        LOG_WRN("Failed to cancel initial counter alarm: %d", cancelErr);
    }

    const int stopErr = counter_stop(mCounterDev);
    if (stopErr != 0)
    {
        LOG_WRN("Failed to stop counter during init: %d", stopErr);
    }

    mTimerFreqHz = counter_get_frequency(mCounterDev);
    mTopValue = counter_get_top_value(mCounterDev);
    if (mTimerFreqHz == 0U || mTopValue == 0U)
    {
        LOG_ERR("Invalid counter parameters: freq=%u Hz, top=%u", mTimerFreqHz, mTopValue);
        return;
    }

    const uint32_t guardTicks = mTopValue / GUARD_PERIOD_DIVISOR;
    const int guardErr = counter_set_guard_period(mCounterDev, guardTicks, COUNTER_GUARD_PERIOD_LATE_TO_SET);
    if (guardErr != 0 && guardErr != -ENOSYS)
    {
        LOG_WRN("Failed to configure counter guard period: %d", guardErr);
    }

    mReady = true;
}

CounterStepTimer::~CounterStepTimer()
{
    if (!mReady)
    {
        return;
    }

    (void)stop();
    mReady = false;
}

bool CounterStepTimer::isReady() const
{
    return mReady;
}

uint32_t CounterStepTimer::nsToTicks(uint32_t intervalNs) const
{
    if (intervalNs == 0U || mTimerFreqHz == 0U)
    {
        return 1U;
    }

    const uint64_t ticks = (static_cast<uint64_t>(intervalNs) * mTimerFreqHz) / NS_PER_SECOND;
    if (ticks == 0ULL)
    {
        return 1U;
    }
    if (ticks > mTopValue)
    {
        return mTopValue;
    }

    return static_cast<uint32_t>(ticks);
}

uint32_t CounterStepTimer::advanceTicks(uint32_t baseTicks, uint32_t deltaTicks) const
{
    if (mTopValue == std::numeric_limits<uint32_t>::max())
    {
        return baseTicks + deltaTicks;
    }

    const uint64_t modulus = static_cast<uint64_t>(mTopValue) + 1ULL;
    return static_cast<uint32_t>((static_cast<uint64_t>(baseTicks) + deltaTicks) % modulus);
}

int CounterStepTimer::armAbsoluteAlarm(uint32_t targetTicks)
{
    if (!mReady || mCounterDev == nullptr)
    {
        return -ENODEV;
    }

    struct counter_alarm_cfg alarmCfg = {};
    alarmCfg.flags = COUNTER_ALARM_CFG_ABSOLUTE | COUNTER_ALARM_CFG_EXPIRE_WHEN_LATE;
    alarmCfg.ticks = targetTicks;
    alarmCfg.callback = alarmHandler;
    alarmCfg.user_data = this;

    const int err = counter_set_channel_alarm(mCounterDev, ALARM_CHANNEL_ID, &alarmCfg);
    if (err == -ETIME)
    {
        // Alarm was already late; counter driver armed immediate expiry at now+1.
        // Resync mNextAlarmTicks to current counter to prevent burst catch-up steps.
        uint32_t nowTicks = 0U;
        if (counter_get_value(mCounterDev, &nowTicks) == 0)
        {
            mNextAlarmTicks = nowTicks;
        }
        return 0;
    }

    return err;
}

int CounterStepTimer::start(uint32_t firstIntervalNs)
{
    if (!mReady || mCounterDev == nullptr)
    {
        LOG_ERR("Step timer is not ready");
        return -ENODEV;
    }

    if (firstIntervalNs == 0U)
    {
        LOG_ERR("Invalid initial step interval: 0 ns");
        return -EINVAL;
    }

    const int startErr = counter_start(mCounterDev);
    if (startErr != 0)
    {
        LOG_ERR("Failed to start counter: %d", startErr);
        return startErr;
    }

    uint32_t nowTicks = 0U;
    const int valErr = counter_get_value(mCounterDev, &nowTicks);
    if (valErr != 0)
    {
        LOG_ERR("Failed to read counter value: %d", valErr);
        (void)counter_stop(mCounterDev);
        return valErr;
    }

    mNextAlarmTicks = advanceTicks(nowTicks, nsToTicks(firstIntervalNs));
    const int alarmErr = armAbsoluteAlarm(mNextAlarmTicks);
    if (alarmErr != 0)
    {
        LOG_ERR("Failed to arm initial step alarm: %d", alarmErr);
        (void)counter_stop(mCounterDev);
        return alarmErr;
    }

    return 0;
}

int CounterStepTimer::scheduleNext(uint32_t intervalNs)
{
    if (!mReady || mCounterDev == nullptr)
    {
        return -ENODEV;
    }

    if (intervalNs == 0U)
    {
        return -EINVAL;
    }

    mNextAlarmTicks = advanceTicks(mNextAlarmTicks, nsToTicks(intervalNs));
    return armAbsoluteAlarm(mNextAlarmTicks);
}

int CounterStepTimer::stop()
{
    if (!mReady || mCounterDev == nullptr)
    {
        return -ENODEV;
    }

    const int cancelErr = counter_cancel_channel_alarm(mCounterDev, ALARM_CHANNEL_ID);
    const int stopErr = counter_stop(mCounterDev);
    if (cancelErr != 0)
    {
        return cancelErr;
    }

    return stopErr;
}

void CounterStepTimer::alarmHandler(const struct device *dev, uint8_t chanId, uint32_t ticks, void *userData)
{
    (void)chanId;
    (void)ticks;

    if (dev == nullptr || userData == nullptr)
    {
        return;
    }

    CounterStepTimer *timer = static_cast<CounterStepTimer *>(userData);
    timer->mCallback.onStepTimerTick();
}
