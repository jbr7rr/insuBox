#ifndef CURRENT_TIME_WRITER_H
#define CURRENT_TIME_WRITER_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <events/EventDispatcher.h>
#include <pump/TimeZoneSetting.h>
#include <utils/IClock.h>

/**
 * @brief Time and time zone from the phone. PumpService decides what to do with them.
 */
namespace bt_cts
{
    constexpr size_t LOCAL_TIME_LEN = 2U;

    using LocalTimeValue = std::array<uint8_t, LOCAL_TIME_LEN>;

    enum class SetTimeResult : uint8_t
    {
        OK,
        WRONG_LENGTH,
        INVALID_VALUE,
        CLOCK_FAILED
    };

    /**
     * @brief Ask PumpService to set the clock to a Current Time value.
     *
     * @param data Received Current Time value.
     * @param len Length of @p data.
     * @param dispatcher Dispatcher that receives `SetClock`.
     * @param clock Pump clock, read back to tell the phone whether it was set.
     * @return `OK` if the clock was set. Nothing is dispatched for a wrong value.
     */
    SetTimeResult writeCurrentTime(const uint8_t *data, size_t len, EventDispatcher &dispatcher, const IClock &clock);

    /**
     * @brief Pass a Local Time Information value (0x2A0F) on to PumpService.
     *
     * @param data Received value: time zone and daylight saving time offset, both in steps of 15 minutes.
     * @param len Length of @p data.
     * @param dispatcher Dispatcher that receives `PhoneTimeZoneReport`.
     * @return `OK` if the value was passed on. The pump may still ask the user before using it.
     */
    SetTimeResult writeLocalTime(const uint8_t *data, size_t len, EventDispatcher &dispatcher);

    /**
     * @brief Encode the time zone the pump uses now as Local Time Information.
     *
     * @param setting Time zone of the pump.
     * @param now UTC time in seconds.
     * @return Encoded value; "unknown" if no time zone is set.
     */
    LocalTimeValue encodeLocalTime(const TimeZoneSetting &setting, time_t now);
} // namespace bt_cts

#endif // CURRENT_TIME_WRITER_H
