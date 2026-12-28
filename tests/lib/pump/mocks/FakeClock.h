#ifndef FAKE_CLOCK_H
#define FAKE_CLOCK_H

#include <utils/IClock.h>

class FakeClock final : public IClock
{
public:
    explicit FakeClock(time_t initial = 1700000000, int64_t initialUptime = 100)
        : mNow(initial), mUptimeSec(initialUptime)
    {
    }

    time_t now() const override
    {
        return mNow;
    }
    int64_t uptimeSeconds() const override
    {
        return mUptimeSec;
    }

    bool set(time_t ts) override
    {
        if (mFailSet)
        {
            return false;
        }
        mNow = ts;
        return true;
    }
    void setFailSet(bool fail)
    {
        mFailSet = fail;
    }
    void setUptime(int64_t sec)
    {
        mUptimeSec = sec;
    }

    /**
     * @brief Advance both wall clock and monotonic uptime together (normal passage of time).
     */
    void advance(time_t seconds)
    {
        mNow += seconds;
        mUptimeSec += static_cast<int64_t>(seconds);
    }

    /**
     * @brief Jump wall clock without changing monotonic uptime (simulates NTP/CTS clock jump).
     */
    void jumpWallClock(time_t deltaSeconds)
    {
        mNow += deltaSeconds;
    }

private:
    time_t mNow;
    int64_t mUptimeSec;
    bool mFailSet{false};
};

#endif // FAKE_CLOCK_H
