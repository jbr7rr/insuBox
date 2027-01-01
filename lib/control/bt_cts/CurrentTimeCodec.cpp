#include "CurrentTimeCodec.h"

#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/timeutil.h>

namespace bt_cts
{
    namespace
    {
        constexpr int TM_YEAR_BASE = 1900;
        constexpr uint8_t CTS_SUNDAY = 7U;

        bool isLeapYear(uint16_t year)
        {
            return ((year % 4U) == 0U && (year % 100U) != 0U) || (year % 400U) == 0U;
        }

        uint8_t daysInMonth(uint16_t year, uint8_t month)
        {
            constexpr std::array<uint8_t, 12> DAYS = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
            if (month < 1U || month > DAYS.size())
            {
                return 0U;
            }
            return (month == 2U && isLeapYear(year)) ? 29U : DAYS[month - 1U];
        }
    } // namespace

    std::optional<CurrentTimeValue> encodeCurrentTime(time_t time, uint8_t adjustReason)
    {
        struct tm parts{};
        if (gmtime_r(&time, &parts) == nullptr)
        {
            return std::nullopt;
        }

        CurrentTimeValue value{};
        sys_put_le16(static_cast<uint16_t>(parts.tm_year + TM_YEAR_BASE), value.data());
        value[2] = static_cast<uint8_t>(parts.tm_mon + 1);
        value[3] = static_cast<uint8_t>(parts.tm_mday);
        value[4] = static_cast<uint8_t>(parts.tm_hour);
        value[5] = static_cast<uint8_t>(parts.tm_min);
        value[6] = static_cast<uint8_t>(parts.tm_sec);
        // CTS counts Monday = 1 to Sunday = 7; tm_wday has Sunday = 0.
        value[7] = (parts.tm_wday == 0) ? CTS_SUNDAY : static_cast<uint8_t>(parts.tm_wday);
        value[9] = adjustReason;
        return value;
    }

    std::optional<time_t> decodeCurrentTime(const uint8_t *data, size_t len)
    {
        if (data == nullptr || len != CURRENT_TIME_LEN)
        {
            return std::nullopt;
        }

        const uint16_t year = sys_get_le16(data);
        const uint8_t month = data[2];
        const uint8_t day = data[3];
        if (year < MIN_YEAR || year > MAX_YEAR || day < 1U || day > daysInMonth(year, month))
        {
            return std::nullopt;
        }
        if (data[4] > 23U || data[5] > 59U || data[6] > 59U)
        {
            return std::nullopt;
        }

        struct tm parts{};
        parts.tm_year = year - TM_YEAR_BASE;
        parts.tm_mon = month - 1;
        parts.tm_mday = day;
        parts.tm_hour = data[4];
        parts.tm_min = data[5];
        parts.tm_sec = data[6];
        return static_cast<time_t>(timeutil_timegm64(&parts));
    }
} // namespace bt_cts
