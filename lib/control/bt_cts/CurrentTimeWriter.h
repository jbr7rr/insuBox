#ifndef CURRENT_TIME_WRITER_H
#define CURRENT_TIME_WRITER_H

#include "CurrentTimeCodec.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <events/EventDispatcher.h>
#include <optional>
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
     * @brief Encode a UTC time as a local CTS Current Time value.
     *
     * @param utc UTC time in seconds.
     * @param setting Time zone of the pump. If invalid, falls back to UTC.
     * @param adjustReason CTS Adjust Reason bitfield (CTS 1.1 §3.1.1.4).
     * @return Encoded value, or `std::nullopt` if the time cannot be converted.
     */
    std::optional<CurrentTimeValue> encodeCurrentTime(time_t utc, const TimeZoneSetting &setting,
                                                      uint8_t adjustReason = 0U);

    /**
     * @brief Ask PumpService to set the clock to a Current Time value.
     *
     * @param data Received Current Time value (local time when @p setting is valid, otherwise UTC).
     * @param len Length of @p data.
     * @param dispatcher Dispatcher that receives `SetClock`.
     * @param clock Pump clock, read back to tell the phone whether it was set.
     * @param setting Time zone of the pump for local-to-UTC conversion.
     * @return `OK` if the clock was set. Nothing is dispatched for a wrong value.
     */
    SetTimeResult writeCurrentTime(const uint8_t *data, size_t len, EventDispatcher &dispatcher, const IClock &clock,
                                   const TimeZoneSetting &setting = {});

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
