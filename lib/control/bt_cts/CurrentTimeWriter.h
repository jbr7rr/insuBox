#ifndef CURRENT_TIME_WRITER_H
#define CURRENT_TIME_WRITER_H

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <events/EventDispatcher.h>

namespace bt_cts
{
    enum class SetTimeResult : uint8_t
    {
        OK,
        WRONG_LENGTH,
        INVALID_TIME,
        CLOCK_FAILED
    };

    /**
     * @brief Set the pump clock from a Current Time value and tell PumpService about it.
     *
     * PumpService checks for clock jumps when it handles the request. Without it, dose totals and the
     * active TBR would rely on the wrong time until its next periodic check.
     *
     * @param data Received Current Time value.
     * @param len Length of @p data.
     * @param dispatcher Dispatcher that receives `RequestPumpState` after the clock was set.
     * @param setClock Sets the system clock, returns 0 on success.
     * @return `OK` if the clock was set. Nothing is dispatched otherwise.
     */
    SetTimeResult writeCurrentTime(const uint8_t *data, size_t len, EventDispatcher &dispatcher,
                                   int (*setClock)(time_t time));
} // namespace bt_cts

#endif // CURRENT_TIME_WRITER_H
