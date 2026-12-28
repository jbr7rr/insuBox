#include <utils/LocalTime.h>

#include <algorithm>
#include <array>

namespace
{
    constexpr int32_t SECONDS_PER_MINUTE = 60;
    constexpr int32_t SECONDS_PER_HOUR = 3600;
    constexpr int64_t DAYS_PER_ERA = 146097; // 400 years
    constexpr int64_t EPOCH_DAY = 719468;    // 0000-03-01 to 1970-01-01
    constexpr int64_t EPOCH_WEEKDAY = 4;     // 1970-01-01 was a Thursday
    constexpr uint8_t DAYS_PER_WEEK = 7U;
    constexpr uint8_t MONTHS_PER_YEAR = 12U;
    constexpr int32_t MIN_YEAR = 1970;
    constexpr int32_t MAX_YEAR = 9999;

    struct DstPeriod
    {
        time_t start;
        time_t end;
    };

    // Howard Hinnant's days_from_civil: exact for the Gregorian calendar, years start in March.
    int64_t daysFromCivil(int32_t year, uint8_t month, uint8_t day)
    {
        const int64_t marchYear = static_cast<int64_t>(year) - (month <= 2U ? 1 : 0);
        const int64_t era = marchYear / 400;
        const int64_t yearOfEra = marchYear - era * 400;
        const int64_t dayOfYear = (153 * (month + (month > 2U ? -3 : 9)) + 2) / 5 + day - 1;
        const int64_t dayOfEra = yearOfEra * 365 + yearOfEra / 4 - yearOfEra / 100 + dayOfYear;
        return era * DAYS_PER_ERA + dayOfEra - EPOCH_DAY;
    }

    CivilTime civilFromSeconds(int64_t seconds)
    {
        const int64_t valid = std::max<int64_t>(seconds, 0);
        const int64_t shiftedDay = valid / local_time::SECONDS_PER_DAY + EPOCH_DAY;
        const int64_t era = shiftedDay / DAYS_PER_ERA;
        const int64_t dayOfEra = shiftedDay - era * DAYS_PER_ERA;
        const int64_t yearOfEra = (dayOfEra - dayOfEra / 1460 + dayOfEra / 36524 - dayOfEra / 146096) / 365;
        const int64_t dayOfYear = dayOfEra - (365 * yearOfEra + yearOfEra / 4 - yearOfEra / 100);
        const int64_t marchMonth = (5 * dayOfYear + 2) / 153;
        const int32_t secondOfDay = static_cast<int32_t>(valid % local_time::SECONDS_PER_DAY);

        CivilTime civil{};
        civil.day = static_cast<uint8_t>(dayOfYear - (153 * marchMonth + 2) / 5 + 1);
        civil.month = static_cast<uint8_t>(marchMonth < 10 ? marchMonth + 3 : marchMonth - 9);
        civil.year = static_cast<int32_t>(yearOfEra + era * 400 + (civil.month <= 2U ? 1 : 0));
        civil.hour = static_cast<uint8_t>(secondOfDay / SECONDS_PER_HOUR);
        civil.minute = static_cast<uint8_t>((secondOfDay % SECONDS_PER_HOUR) / SECONDS_PER_MINUTE);
        civil.second = static_cast<uint8_t>(secondOfDay % SECONDS_PER_MINUTE);
        return civil;
    }

    int32_t standardOffset(const TimeZone &zone)
    {
        return static_cast<int32_t>(zone.standardOffsetMinutes) * SECONDS_PER_MINUTE;
    }

    int32_t dstOffset(const TimeZone &zone)
    {
        return standardOffset(zone) + static_cast<int32_t>(zone.dstShiftMinutes) * SECONDS_PER_MINUTE;
    }

    time_t changeTime(int32_t year, const DstChange &change, int32_t offsetBefore)
    {
        const int64_t firstDay = daysFromCivil(year, change.month, 1U);
        const int64_t firstWeekday = (firstDay + EPOCH_WEEKDAY) % DAYS_PER_WEEK;
        int64_t day = (change.weekday + DAYS_PER_WEEK - firstWeekday) % DAYS_PER_WEEK +
                      static_cast<int64_t>(change.week - 1) * DAYS_PER_WEEK;
        if (day >= local_time::daysInMonth(year, change.month))
        {
            day -= DAYS_PER_WEEK; // Week 5 means the last one, which can be the fourth
        }
        return static_cast<time_t>((firstDay + day) * local_time::SECONDS_PER_DAY +
                                   static_cast<int64_t>(change.minutes) * SECONDS_PER_MINUTE - offsetBefore);
    }

    DstPeriod dstPeriod(const TimeZone &zone, int32_t year)
    {
        return DstPeriod{changeTime(year, zone.dstStart, standardOffset(zone)),
                         changeTime(year, zone.dstEnd, dstOffset(zone))};
    }

    int32_t standardYear(const TimeZone &zone, time_t utc)
    {
        return civilFromSeconds(static_cast<int64_t>(utc) + standardOffset(zone)).year;
    }
} // namespace

namespace local_time
{
    uint8_t daysInMonth(int32_t year, uint8_t month)
    {
        constexpr std::array<uint8_t, MONTHS_PER_YEAR> DAYS = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
        if (month < 1U || month > MONTHS_PER_YEAR)
        {
            return 0U;
        }
        const bool leapYear = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
        return (month == 2U && leapYear) ? 29U : DAYS[month - 1U];
    }

    int32_t offsetSeconds(const TimeZone &zone, time_t utc)
    {
        if (!zone.hasDst())
        {
            return standardOffset(zone);
        }
        const DstPeriod period = dstPeriod(zone, standardYear(zone, utc));
        // In the southern hemisphere DST starts late in the year and ends early in the next one.
        const bool isDst = (period.start < period.end) ? (utc >= period.start && utc < period.end)
                                                       : (utc >= period.start || utc < period.end);
        return isDst ? dstOffset(zone) : standardOffset(zone);
    }

    time_t nextOffsetChange(const TimeZone &zone, time_t utc)
    {
        if (!zone.hasDst())
        {
            return 0;
        }
        const int32_t year = standardYear(zone, utc);
        const DstPeriod thisYear = dstPeriod(zone, year);
        const DstPeriod nextYear = dstPeriod(zone, year + 1);
        time_t next = 0;
        for (const time_t change : {thisYear.start, thisYear.end, nextYear.start, nextYear.end})
        {
            if (change > utc && (next == 0 || change < next))
            {
                next = change;
            }
        }
        return next;
    }

    int32_t dayNumber(const TimeZone &zone, time_t utc)
    {
        const int64_t localSeconds = static_cast<int64_t>(utc) + offsetSeconds(zone, utc);
        return static_cast<int32_t>(std::max<int64_t>(localSeconds, 0) / SECONDS_PER_DAY);
    }

    CivilTime fromUtc(const TimeZone &zone, time_t utc)
    {
        return civilFromSeconds(static_cast<int64_t>(utc) + offsetSeconds(zone, utc));
    }

    UtcMatches toUtc(const TimeZone &zone, const CivilTime &local)
    {
        UtcMatches matches{};
        if (local.year < MIN_YEAR || local.year > MAX_YEAR || local.day < 1U ||
            local.day > daysInMonth(local.year, local.month) || local.hour > 23U || local.minute > 59U ||
            local.second > 59U)
        {
            return matches;
        }

        const int64_t localSeconds = daysFromCivil(local.year, local.month, local.day) * SECONDS_PER_DAY +
                                     static_cast<int64_t>(local.hour) * SECONDS_PER_HOUR +
                                     static_cast<int64_t>(local.minute) * SECONDS_PER_MINUTE + local.second;
        const time_t withStandard = static_cast<time_t>(localSeconds - standardOffset(zone));
        const time_t withDst = static_cast<time_t>(localSeconds - dstOffset(zone));
        const bool standardFits = offsetSeconds(zone, withStandard) == standardOffset(zone);
        const bool dstFits = zone.hasDst() && offsetSeconds(zone, withDst) == dstOffset(zone);

        if (standardFits && dstFits)
        {
            matches.count = 2U;
            matches.first = std::min(withStandard, withDst);
            matches.second = std::max(withStandard, withDst);
        }
        else if (standardFits || dstFits)
        {
            matches.count = 1U;
            matches.first = standardFits ? withStandard : withDst;
        }
        return matches;
    }
} // namespace local_time
