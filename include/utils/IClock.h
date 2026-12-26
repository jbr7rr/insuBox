#ifndef ICLOCK_H
#define ICLOCK_H

#include <cstdint>
#include <ctime>
#include <zephyr/kernel.h>

class IClock
{
public:
    virtual ~IClock() = default;

    /**
     * @brief Return current wall-clock Unix timestamp in seconds.
     */
    virtual time_t now() const = 0;

    /**
     * @brief Return monotonic uptime in seconds since boot.
     */
    virtual int64_t uptimeSeconds() const = 0;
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

    int64_t uptimeSeconds() const override
    {
        return k_uptime_get() / 1000;
    }
};

#endif // ICLOCK_H
