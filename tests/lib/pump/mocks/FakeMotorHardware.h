#ifndef FAKE_MOTOR_HARDWARE_H
#define FAKE_MOTOR_HARDWARE_H

#include <pump/insubox/motor/IStepTimer.h>
#include <pump/insubox/motor/IStepperDriver.h>
#include <zephyr/kernel.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class FakeMotorEventLog
{
public:
    void record(const std::string &entry)
    {
        k_spinlock_key_t key = k_spin_lock(&mLock);
        mEvents.push_back(entry);
        k_spin_unlock(&mLock, key);
    }

    std::vector<std::string> snapshot()
    {
        k_spinlock_key_t key = k_spin_lock(&mLock);
        std::vector<std::string> copy = mEvents;
        k_spin_unlock(&mLock, key);
        return copy;
    }

    void clear()
    {
        k_spinlock_key_t key = k_spin_lock(&mLock);
        mEvents.clear();
        k_spin_unlock(&mLock, key);
    }

private:
    struct k_spinlock mLock = {};
    std::vector<std::string> mEvents;
};

class FakeStepperDriver : public IStepperDriver
{
public:
    struct State
    {
        MicrostepMode lastMicrostep = MicrostepMode::Full;
        uint32_t setMicrostepCount = 0;
        bool sleeping = true;
        bool enabled = false;
        bool directionForward = true;
        bool faultIrqEnabled = false;
        bool faultActive = false;
        uint32_t faultActiveOnCall = 0;
        mutable uint32_t isFaultActiveCallCount = 0;
        std::function<void()> onEnableFaultIrq;
        uint32_t enableCount = 0;
        uint32_t disableCount = 0;
        uint32_t stepPulseCount = 0;
        int32_t signedStepCount = 0;
        uint32_t lastPwmPeriodNs = 0;
        uint32_t lastPwmPulseNs = 0;
        int64_t lastEnableTimestampMs = -1;
        int64_t lastDisableTimestampMs = -1;
        std::vector<uint32_t> pwmPeriodHistoryNs;
        std::vector<uint32_t> pwmPulseHistoryNs;
        int setMicrostepErr = 0;
        int setSleepErr = 0;
        int setEnableErr = 0;
        int setVrefErr = 0;
        int setDirectionErr = 0;
        int pulseStepErr = 0;
        int enableFaultIrqErr = 0;
        int disableFaultIrqErr = 0;
        int isFaultActiveErr = 0;
    };

    State state = {};

    explicit FakeStepperDriver(FakeMotorEventLog &log) : mLog(log) {}

    void reset()
    {
        state = {};
    }

    int setMicrostep(MicrostepMode mode) override
    {
        mLog.record("setMicrostep(" + std::to_string(static_cast<uint16_t>(mode)) + ")");
        if (state.setMicrostepErr != 0)
        {
            return state.setMicrostepErr;
        }
        state.lastMicrostep = mode;
        state.setMicrostepCount++;
        return 0;
    }

    int setSleep(bool sleeping) override
    {
        mLog.record(sleeping ? "setSleep(true)" : "setSleep(false)");
        if (state.setSleepErr != 0)
        {
            return state.setSleepErr;
        }
        state.sleeping = sleeping;
        return 0;
    }

    int setEnable(bool enabled) override
    {
        mLog.record(enabled ? "setEnable(true)" : "setEnable(false)");
        if (state.setEnableErr != 0)
        {
            return state.setEnableErr;
        }
        state.enabled = enabled;
        if (enabled)
        {
            state.enableCount++;
            state.lastEnableTimestampMs = k_uptime_get();
        }
        else
        {
            state.disableCount++;
            state.lastDisableTimestampMs = k_uptime_get();
        }
        return 0;
    }

    int setVrefPwm(uint32_t periodNs, uint32_t pulseNs) override
    {
        mLog.record("setVrefPwm(" + std::to_string(periodNs) + "," + std::to_string(pulseNs) + ")");
        if (state.setVrefErr != 0)
        {
            return state.setVrefErr;
        }
        state.lastPwmPeriodNs = periodNs;
        state.lastPwmPulseNs = pulseNs;
        state.pwmPeriodHistoryNs.push_back(periodNs);
        state.pwmPulseHistoryNs.push_back(pulseNs);
        return 0;
    }

    int setDirection(bool forward) override
    {
        mLog.record(forward ? "setDirection(true)" : "setDirection(false)");
        if (state.setDirectionErr != 0)
        {
            return state.setDirectionErr;
        }
        state.directionForward = forward;
        return 0;
    }

    int pulseStep() override
    {
        if (state.pulseStepErr != 0)
        {
            return state.pulseStepErr;
        }
        state.stepPulseCount++;
        state.signedStepCount += state.directionForward ? 1 : -1;
        return 0;
    }

    int enableFaultIrq() override
    {
        mLog.record("enableFaultIrq");
        if (state.enableFaultIrqErr != 0)
        {
            return state.enableFaultIrqErr;
        }
        state.faultIrqEnabled = true;
        if (state.onEnableFaultIrq)
        {
            state.onEnableFaultIrq();
        }
        return 0;
    }

    int disableFaultIrq() override
    {
        mLog.record("disableFaultIrq");
        if (state.disableFaultIrqErr != 0)
        {
            return state.disableFaultIrqErr;
        }
        state.faultIrqEnabled = false;
        return 0;
    }

    int isFaultActive(bool &faulted) const override
    {
        mLog.record("isFaultActive");
        state.isFaultActiveCallCount++;
        if (state.isFaultActiveErr != 0)
        {
            return state.isFaultActiveErr;
        }
        faulted = state.faultActive ||
                  (state.faultActiveOnCall > 0U && state.isFaultActiveCallCount >= state.faultActiveOnCall);
        return 0;
    }

private:
    FakeMotorEventLog &mLog;
};

class FakeStepTimer : public IStepTimer
{
public:
    struct State
    {
        bool running = false;
        uint32_t startCount = 0;
        uint32_t stopCount = 0;
        uint32_t scheduleCallCount = 0;
        int64_t lastStartTimestampMs = -1;
        std::vector<uint32_t> intervalHistoryNs;
        int startErr = 0;
        int scheduleNextErr = 0;
        uint32_t scheduleNextFailAtCall = 0;
        int stopErr = 0;
    };

    State state = {};

    explicit FakeStepTimer(FakeMotorEventLog &log) : mLog(log)
    {
        k_sem_init(&mStartedSem, 0, 10);
    }

    void reset()
    {
        state = {};
        k_sem_reset(&mStartedSem);
    }

    int waitForStart(int timeoutMs = 200)
    {
        return k_sem_take(&mStartedSem, K_MSEC(timeoutMs));
    }

    int start(uint32_t firstIntervalNs) override
    {
        mLog.record("timer.start");
        if (state.startErr != 0)
        {
            return state.startErr;
        }
        state.running = true;
        state.startCount++;
        state.scheduleCallCount = 0;
        state.lastStartTimestampMs = k_uptime_get();
        state.intervalHistoryNs.push_back(firstIntervalNs);
        k_sem_give(&mStartedSem);
        return 0;
    }

    int scheduleNext(uint32_t intervalNs) override
    {
        state.scheduleCallCount++;
        if (state.scheduleNextErr != 0 &&
            (state.scheduleNextFailAtCall == 0 || state.scheduleCallCount >= state.scheduleNextFailAtCall))
        {
            return state.scheduleNextErr;
        }
        state.intervalHistoryNs.push_back(intervalNs);
        return 0;
    }

    int stop() override
    {
        mLog.record("timer.stop");
        if (state.stopErr != 0)
        {
            return state.stopErr;
        }
        state.running = false;
        state.stopCount++;
        return 0;
    }

private:
    FakeMotorEventLog &mLog;
    struct k_sem mStartedSem = {};
};

#endif // FAKE_MOTOR_HARDWARE_H
