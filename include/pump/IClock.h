#ifndef ICLOCK_H
#define ICLOCK_H

#include <ctime>

class IClock
{
public:
    virtual ~IClock() = default;

    /**
     * @brief Return current wall-clock Unix timestamp in seconds.
     */
    virtual time_t now() const = 0;
};

class SystemClock final : public IClock
{
public:
    time_t now() const override
    {
        struct timespec ts = {};
        if (clock_gettime(CLOCK_REALTIME, &ts) != 0)
        {
            return 0;
        }
        return ts.tv_sec;
    }
};

#endif // ICLOCK_H
