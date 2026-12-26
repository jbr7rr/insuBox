#ifndef ICLOCK_H
#define ICLOCK_H

#include <cstdint>
#include <ctime>
#include <zephyr/kernel.h>

class IClock
{
public:
    /**
     * @brief Virtual destructor.
     */
    virtual ~IClock() = default;

    /**
     * @brief Return current wall-clock Unix timestamp in seconds.
     *
     * @return Wall-clock Unix epoch timestamp in seconds, or 0 if unavailable.
     */
    virtual time_t now() const = 0;

    /**
     * @brief Return monotonic uptime in seconds since boot.
     *
     * @return Monotonic uptime in whole seconds.
     */
    virtual int64_t uptimeSeconds() const = 0;
};

/**
 * @brief Production `IClock` implementation backed by Zephyr `CLOCK_REALTIME` and `k_uptime_get()`.
 */
class SystemClock final : public IClock
{
public:
    /**
     * @brief Read current wall-clock Unix timestamp from `CLOCK_REALTIME`.
     *
     * @return Wall-clock Unix epoch timestamp in seconds, or 0 on clock read failure.
     */
    time_t now() const override
    {
        struct timespec ts = {};
        if (clock_gettime(CLOCK_REALTIME, &ts) != 0)
        {
            return 0;
        }
        return ts.tv_sec;
    }

    /**
     * @brief Read monotonic uptime in seconds from `k_uptime_get()`.
     *
     * @return Monotonic uptime in whole seconds.
     */
    int64_t uptimeSeconds() const override
    {
        return k_uptime_get() / 1000;
    }
};

#endif // ICLOCK_H
