#ifndef IB_WATCHDOG_H
#define IB_WATCHDOG_H

#include <cstdint>

/**
 * @brief Hardware watchdog supervisor and boot reset-cause helper.
 */
class Watchdog
{
public:
    static constexpr uint32_t DEFAULT_TIMEOUT_MS = 8000U;

    /**
     * @brief Inspect the hardware reset cause and start the periodic hardware watchdog feeder.
     *
     * @param timeoutMs Hardware watchdog timeout window in milliseconds (fed at half this interval).
     * @return 0 on success (or when hardware watchdog is not enabled), or a negative `errno` code.
     */
    static int init(uint32_t timeoutMs = DEFAULT_TIMEOUT_MS);

    /**
     * @brief Return whether the previous MCU reset was caused by the hardware watchdog.
     *
     * @return True if `RESET_WATCHDOG` was reported by `hwinfo` at boot, false otherwise.
     */
    static bool wasWatchdogReset();

    /**
     * @brief Manually feed the hardware watchdog channel if active.
     *
     * @return 0 on success, or a negative `errno` code on failure.
     */
    static int feed();
};

#endif // IB_WATCHDOG_H
