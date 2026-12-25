#ifndef FAKE_CLOCK_H
#define FAKE_CLOCK_H

#include <pump/IClock.h>

class FakeClock final : public IClock
{
public:
    explicit FakeClock(time_t initial = 1700000000) : mNow(initial) {}

    time_t now() const override
    {
        return mNow;
    }

    void set(time_t ts)
    {
        mNow = ts;
    }
    void advance(time_t seconds)
    {
        mNow += seconds;
    }

private:
    time_t mNow;
};

#endif // FAKE_CLOCK_H
