#ifndef HMI_UI_TIME_TEXT_H
#define HMI_UI_TIME_TEXT_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <pump/TimeZoneSetting.h>
#include <utils/TimeZonePlaces.h>

namespace hmi_ui
{
    /**
     * @brief Compute ceiling remaining minutes between @p now and @p endTs, clamped to @p maxMinutes.
     *
     * @param now Current UTC timestamp in seconds.
     * @param endTs Target end UTC timestamp in seconds.
     * @param maxMinutes Upper bound on returned minutes.
     * @return Remaining minutes in `[0, maxMinutes]`.
     */
    inline uint16_t computeRemainingMinutes(time_t now, time_t endTs, uint16_t maxMinutes)
    {
        if (now <= 0 || endTs <= now)
        {
            return 0U;
        }
        const int64_t remSec = static_cast<int64_t>(endTs - now);
        const int64_t remMin = (remSec + 59) / 60;
        return static_cast<uint16_t>(std::min<int64_t>(remMin, maxMinutes));
    }

    /**
     * @brief Format a duration in minutes as `"Xh YYm"` (or `"XhYYm"` when @p spaced is false) or `"Ym"`.
     *
     * @param minutes Duration in minutes.
     * @param buf Destination buffer.
     * @param size Size of @p buf in bytes.
     * @param spaced True to insert a space between hours and minutes (`"1h 05m"`), false for compact (`"1h05m"`).
     */
    inline void formatDurationMinutes(uint16_t minutes, char *buf, size_t size, bool spaced = true)
    {
        if (buf == nullptr || size == 0U)
        {
            return;
        }
        const unsigned h = static_cast<unsigned>(minutes / 60U);
        const unsigned m = static_cast<unsigned>(minutes % 60U);
        if (h == 0U)
        {
            snprintf(buf, size, "%um", m);
        }
        else if (spaced)
        {
            snprintf(buf, size, "%uh %02um", h, m);
        }
        else
        {
            snprintf(buf, size, "%uh%02um", h, m);
        }
    }

    /**
     * @brief Write an offset as "UTC+5:30" or "UTC-5".
     *
     * @param minutes Offset from UTC in minutes.
     * @param buf Receives the text.
     * @param size Size of @p buf.
     */
    inline void formatUtcOffset(int32_t minutes, char *buf, size_t size)
    {
        const char sign = (minutes < 0) ? '-' : '+';
        const int hours = static_cast<int>(std::abs(minutes) / 60);
        const int rest = static_cast<int>(std::abs(minutes) % 60);
        if (rest == 0)
        {
            snprintf(buf, size, "UTC%c%d", sign, hours);
        }
        else
        {
            snprintf(buf, size, "UTC%c%d:%02d", sign, hours, rest);
        }
    }

    /**
     * @brief Write the name of the time zone: the place, or the offset if no place was chosen.
     *
     * @param setting Time zone of the pump.
     * @param buf Receives the text.
     * @param size Size of @p buf.
     */
    inline void formatTimeZone(const TimeZoneSetting &setting, char *buf, size_t size)
    {
        if (!setting.isValid())
        {
            snprintf(buf, size, "Not set");
        }
        else if (setting.source == TimeZoneSource::PLACE)
        {
            snprintf(buf, size, "%s", TIME_ZONE_PLACES[setting.placeIndex].label);
        }
        else
        {
            formatUtcOffset(setting.offsets.totalMinutes(), buf, size);
        }
    }
} // namespace hmi_ui

#endif // HMI_UI_TIME_TEXT_H
