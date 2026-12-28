#ifndef ICLOCK_H
#define ICLOCK_H

#include <cstdint>
#include <ctime>
#include <zephyr/kernel.h>
#include <zephyr/sys/clock.h>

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

    /**
     * @brief Set the wall clock.
     *
     * @param time Unix timestamp in seconds.
     * @return True on success.
     */
    virtual bool set(time_t time) = 0;
};

/**
 * @brief Production `IClock` implementation backed by Zephyr's real-time clock and `k_uptime_get()`.
 *
 * @details Uses Zephyr's own calls, not `clock_gettime()`: on `native_sim` that one reads the computer's clock.
 */
class SystemClock final : public IClock
{
public:
    /**
     * @brief Read the current wall-clock Unix timestamp.
     *
     * @return Wall-clock Unix epoch timestamp in seconds, or 0 on clock read failure.
     */
    time_t now() const override
    {
        struct timespec ts = {};
        if (sys_clock_gettime(SYS_CLOCK_REALTIME, &ts) != 0)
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

    /**
     * @brief Set the wall clock.
     *
     * @param time Unix timestamp in seconds.
     * @return True on success.
     */
    bool set(time_t time) override
    {
        struct timespec ts = {};
        ts.tv_sec = time;
        return sys_clock_settime(SYS_CLOCK_REALTIME, &ts) == 0;
    }
};

#endif // ICLOCK_H
