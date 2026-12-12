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
    explicit FakeStepperDriver(FakeMotorEventLog &log) : mLog(log) {}

    int setMicrostep(MicrostepMode mode) override
    {
        mLog.record("setMicrostep(" + std::to_string(static_cast<uint16_t>(mode)) + ")");
        if (mSetMicrostepErr != 0)
        {
            return mSetMicrostepErr;
        }
        mLastMicrostep = mode;
        mSetMicrostepCount++;
        return 0;
    }

    int setSleep(bool sleeping) override
    {
        mLog.record(sleeping ? "setSleep(true)" : "setSleep(false)");
        if (mSetSleepErr != 0)
        {
            return mSetSleepErr;
        }
        mSleeping = sleeping;
        return 0;
    }

    int setEnable(bool enabled) override
    {
        mLog.record(enabled ? "setEnable(true)" : "setEnable(false)");
        if (mSetEnableErr != 0)
        {
            return mSetEnableErr;
        }
        mEnabled = enabled;
        if (enabled)
        {
            mEnableCount++;
            mLastEnableTimestampMs = k_uptime_get();
        }
        else
        {
            mDisableCount++;
        }
        return 0;
    }

    int setVrefPwm(uint32_t periodNs, uint32_t pulseNs) override
    {
        mLog.record("setVrefPwm(" + std::to_string(periodNs) + "," + std::to_string(pulseNs) + ")");
        if (mSetVrefErr != 0)
        {
            return mSetVrefErr;
        }
        mLastPwmPeriodNs = periodNs;
        mLastPwmPulseNs = pulseNs;
        mPwmPeriodHistoryNs.push_back(periodNs);
        mPwmPulseHistoryNs.push_back(pulseNs);
        return 0;
    }

    int setDirection(bool forward) override
    {
        mLog.record(forward ? "setDirection(true)" : "setDirection(false)");
        if (mSetDirectionErr != 0)
        {
            return mSetDirectionErr;
        }
        mDirectionForward = forward;
        return 0;
    }

    int pulseStep() override
    {
        if (mPulseStepErr != 0)
        {
            return mPulseStepErr;
        }
        mStepPulseCount++;
        mSignedStepCount += mDirectionForward ? 1 : -1;
        return 0;
    }

    int enableFaultIrq() override
    {
        mLog.record("enableFaultIrq");
        if (mEnableFaultIrqErr != 0)
        {
            return mEnableFaultIrqErr;
        }
        mFaultIrqEnabled = true;
        if (mOnEnableFaultIrq)
        {
            mOnEnableFaultIrq();
        }
        return 0;
    }

    int disableFaultIrq() override
    {
        mLog.record("disableFaultIrq");
        if (mDisableFaultIrqErr != 0)
        {
            return mDisableFaultIrqErr;
        }
        mFaultIrqEnabled = false;
        return 0;
    }

    int isFaultActive(bool &faulted) const override
    {
        mLog.record("isFaultActive");
        mIsFaultActiveCallCount++;
        if (mIsFaultActiveErr != 0)
        {
            return mIsFaultActiveErr;
        }
        faulted = mFaultActive || (mFaultActiveOnCall > 0U && mIsFaultActiveCallCount >= mFaultActiveOnCall);
        return 0;
    }

    void reset()
    {
        mLastMicrostep = MicrostepMode::Full;
        mSetMicrostepCount = 0;
        mSleeping = true;
        mEnabled = false;
        mDirectionForward = true;
        mFaultIrqEnabled = false;
        mFaultActive = false;
        mFaultActiveOnCall = 0;
        mIsFaultActiveCallCount = 0;
        mOnEnableFaultIrq = nullptr;
        mEnableCount = 0;
        mDisableCount = 0;
        mStepPulseCount = 0;
        mSignedStepCount = 0;
        mLastPwmPeriodNs = 0;
        mLastPwmPulseNs = 0;
        mLastEnableTimestampMs = -1;
        mPwmPeriodHistoryNs.clear();
        mPwmPulseHistoryNs.clear();
        mSetMicrostepErr = 0;
        mSetSleepErr = 0;
        mSetEnableErr = 0;
        mSetVrefErr = 0;
        mSetDirectionErr = 0;
        mPulseStepErr = 0;
        mEnableFaultIrqErr = 0;
        mDisableFaultIrqErr = 0;
        mIsFaultActiveErr = 0;
    }

    MicrostepMode getLastMicrostep() const
    {
        return mLastMicrostep;
    }
    uint32_t getSetMicrostepCount() const
    {
        return mSetMicrostepCount;
    }
    bool isSleeping() const
    {
        return mSleeping;
    }
    bool isEnabled() const
    {
        return mEnabled;
    }
    bool isDirectionForward() const
    {
        return mDirectionForward;
    }
    bool isFaultIrqEnabled() const
    {
        return mFaultIrqEnabled;
    }
    uint32_t getEnableCount() const
    {
        return mEnableCount;
    }
    uint32_t getDisableCount() const
    {
        return mDisableCount;
    }
    uint32_t getStepPulseCount() const
    {
        return mStepPulseCount;
    }
    int32_t getSignedStepCount() const
    {
        return mSignedStepCount;
    }
    uint32_t getLastPwmPeriodNs() const
    {
        return mLastPwmPeriodNs;
    }
    uint32_t getLastPwmPulseNs() const
    {
        return mLastPwmPulseNs;
    }
    int64_t getLastEnableTimestampMs() const
    {
        return mLastEnableTimestampMs;
    }
    const std::vector<uint32_t> &getPwmPeriodHistoryNs() const
    {
        return mPwmPeriodHistoryNs;
    }
    const std::vector<uint32_t> &getPwmPulseHistoryNs() const
    {
        return mPwmPulseHistoryNs;
    }

    void setFaultActive(bool active)
    {
        mFaultActive = active;
    }
    void setFaultActiveOnCall(uint32_t callNumber)
    {
        mFaultActiveOnCall = callNumber;
    }
    void setOnEnableFaultIrqCallback(std::function<void()> cb)
    {
        mOnEnableFaultIrq = std::move(cb);
    }
    void setSetMicrostepErr(int err)
    {
        mSetMicrostepErr = err;
    }
    void setSetSleepErr(int err)
    {
        mSetSleepErr = err;
    }
    void setSetEnableErr(int err)
    {
        mSetEnableErr = err;
    }
    void setSetVrefErr(int err)
    {
        mSetVrefErr = err;
    }
    void setSetDirectionErr(int err)
    {
        mSetDirectionErr = err;
    }
    void setPulseStepErr(int err)
    {
        mPulseStepErr = err;
    }
    void setEnableFaultIrqErr(int err)
    {
        mEnableFaultIrqErr = err;
    }
    void setIsFaultActiveErr(int err)
    {
        mIsFaultActiveErr = err;
    }

private:
    FakeMotorEventLog &mLog;
    MicrostepMode mLastMicrostep = MicrostepMode::Full;
    uint32_t mSetMicrostepCount = 0;
    bool mSleeping = true;
    bool mEnabled = false;
    bool mDirectionForward = true;
    bool mFaultIrqEnabled = false;
    bool mFaultActive = false;
    uint32_t mFaultActiveOnCall = 0;
    mutable uint32_t mIsFaultActiveCallCount = 0;
    std::function<void()> mOnEnableFaultIrq;
    uint32_t mEnableCount = 0;
    uint32_t mDisableCount = 0;
    uint32_t mStepPulseCount = 0;
    int32_t mSignedStepCount = 0;
    uint32_t mLastPwmPeriodNs = 0;
    uint32_t mLastPwmPulseNs = 0;
    int64_t mLastEnableTimestampMs = -1;
    std::vector<uint32_t> mPwmPeriodHistoryNs;
    std::vector<uint32_t> mPwmPulseHistoryNs;

    int mSetMicrostepErr = 0;
    int mSetSleepErr = 0;
    int mSetEnableErr = 0;
    int mSetVrefErr = 0;
    int mSetDirectionErr = 0;
    int mPulseStepErr = 0;
    int mEnableFaultIrqErr = 0;
    int mDisableFaultIrqErr = 0;
    int mIsFaultActiveErr = 0;
};

class FakeStepTimer : public IStepTimer
{
public:
    explicit FakeStepTimer(FakeMotorEventLog &log) : mLog(log)
    {
        k_sem_init(&mStartedSem, 0, 10);
    }

    int start(uint32_t firstIntervalNs) override
    {
        mLog.record("timer.start");
        if (mStartErr != 0)
        {
            return mStartErr;
        }
        mRunning = true;
        mStartCount++;
        mScheduleCallCount = 0;
        mLastStartTimestampMs = k_uptime_get();
        mIntervalHistoryNs.push_back(firstIntervalNs);
        k_sem_give(&mStartedSem);
        return 0;
    }

    int scheduleNext(uint32_t intervalNs) override
    {
        mScheduleCallCount++;
        if (mScheduleNextErr != 0 && (mScheduleNextFailAtCall == 0 || mScheduleCallCount >= mScheduleNextFailAtCall))
        {
            return mScheduleNextErr;
        }
        mIntervalHistoryNs.push_back(intervalNs);
        return 0;
    }

    int stop() override
    {
        mLog.record("timer.stop");
        if (mStopErr != 0)
        {
            return mStopErr;
        }
        mRunning = false;
        mStopCount++;
        return 0;
    }

    void reset()
    {
        mRunning = false;
        mStartCount = 0;
        mStopCount = 0;
        mScheduleCallCount = 0;
        mLastStartTimestampMs = -1;
        mIntervalHistoryNs.clear();
        mStartErr = 0;
        mScheduleNextErr = 0;
        mScheduleNextFailAtCall = 0;
        mStopErr = 0;
        k_sem_reset(&mStartedSem);
    }

    int waitForStart(int timeoutMs = 200)
    {
        return k_sem_take(&mStartedSem, K_MSEC(timeoutMs));
    }

    bool isRunning() const
    {
        return mRunning;
    }
    uint32_t getStartCount() const
    {
        return mStartCount;
    }
    uint32_t getStopCount() const
    {
        return mStopCount;
    }
    int64_t getLastStartTimestampMs() const
    {
        return mLastStartTimestampMs;
    }
    const std::vector<uint32_t> &getIntervalHistoryNs() const
    {
        return mIntervalHistoryNs;
    }

    void setStartErr(int err)
    {
        mStartErr = err;
    }
    void setScheduleNextErr(int err, uint32_t failAtCall = 0)
    {
        mScheduleNextErr = err;
        mScheduleNextFailAtCall = failAtCall;
    }
    void setStopErr(int err)
    {
        mStopErr = err;
    }

private:
    FakeMotorEventLog &mLog;
    bool mRunning = false;
    uint32_t mStartCount = 0;
    uint32_t mStopCount = 0;
    uint32_t mScheduleCallCount = 0;
    int64_t mLastStartTimestampMs = -1;
    std::vector<uint32_t> mIntervalHistoryNs;
    int mStartErr = 0;
    int mScheduleNextErr = 0;
    uint32_t mScheduleNextFailAtCall = 0;
    int mStopErr = 0;
    struct k_sem mStartedSem = {};
};

#endif // FAKE_MOTOR_HARDWARE_H
