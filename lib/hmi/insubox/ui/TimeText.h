#ifndef HMI_UI_TIME_TEXT_H
#define HMI_UI_TIME_TEXT_H

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <pump/TimeZoneSetting.h>
#include <utils/TimeZonePlaces.h>

namespace hmi_ui
{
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
