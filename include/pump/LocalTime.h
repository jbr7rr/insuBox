#ifndef LOCAL_TIME_H
#define LOCAL_TIME_H

#include <cstdint>
#include <ctime>

/**
 * @brief When daylight saving time starts or ends: the nth weekday of a month, at a local time.
 */
struct DstChange
{
    uint8_t month{0U};   ///< 1..12, 0 = no daylight saving time
    uint8_t week{0U};    ///< 1..5, 5 = the last one in the month
    uint8_t weekday{0U}; ///< 0 = Sunday .. 6 = Saturday
    int16_t minutes{0};  ///< Minutes after midnight, in the local time that ends at this change
};

/**
 * @brief Offset from UTC and the yearly daylight saving time (DST) rule.
 */
struct TimeZone
{
    static constexpr int16_t MIN_OFFSET_MINUTES = -12 * 60;
    static constexpr int16_t MAX_OFFSET_MINUTES = 14 * 60;
    static constexpr int16_t OFFSET_STEP_MINUTES = 15;

    int16_t standardOffsetMinutes{0};
    int16_t dstShiftMinutes{0};
    DstChange dstStart{};
    DstChange dstEnd{};

    /**
     * @brief Check whether this zone has daylight saving time.
     *
     * @return True if the clock changes twice a year.
     */
    bool hasDst() const
    {
        return dstShiftMinutes != 0 && dstStart.month != 0U && dstEnd.month != 0U;
    }
};

/**
 * @brief Calendar date and time of day.
 */
struct CivilTime
{
    int32_t year{1970};
    uint8_t month{1U};
    uint8_t day{1U};
    uint8_t hour{0U};
    uint8_t minute{0U};
    uint8_t second{0U};
};

/**
 * @brief UTC times that match a local time.
 *
 * @details None when the clock skips the local time, two when the clock shows it twice.
 */
struct UtcMatches
{
    uint8_t count{0U};
    time_t first{0};
    time_t second{0};
};

/**
 * @brief Conversion between UTC and local time. No state, no allocation.
 */
namespace local_time
{
    constexpr int32_t SECONDS_PER_DAY = 86400;

    /**
     * @brief Get the number of days in a month.
     *
     * @param year Four-digit year.
     * @param month Month, 1..12.
     * @return Number of days, or 0 if @p month is invalid.
     */
    uint8_t daysInMonth(int32_t year, uint8_t month);

    /**
     * @brief Get the offset from UTC at a given time, including daylight saving time.
     *
     * @param zone Time zone.
     * @param utc UTC time in seconds.
     * @return Seconds to add to UTC to get local time.
     */
    int32_t offsetSeconds(const TimeZone &zone, time_t utc);

    /**
     * @brief Find the next start or end of daylight saving time.
     *
     * @param zone Time zone.
     * @param utc UTC time in seconds.
     * @return First moment after @p utc with another offset, or 0 if the offset never changes.
     */
    time_t nextOffsetChange(const TimeZone &zone, time_t utc);

    /**
     * @brief Get the local calendar day as a day number, for daily totals.
     *
     * @param zone Time zone.
     * @param utc UTC time in seconds.
     * @return Days since 1970-01-01 in local time.
     */
    int32_t dayNumber(const TimeZone &zone, time_t utc);

    /**
     * @brief Convert UTC to local date and time.
     *
     * @param zone Time zone.
     * @param utc UTC time in seconds.
     * @return Local date and time.
     */
    CivilTime fromUtc(const TimeZone &zone, time_t utc);

    /**
     * @brief Convert a local date and time to UTC.
     *
     * @param zone Time zone.
     * @param local Local date and time.
     * @return Matching UTC times, oldest first. None if @p local does not exist.
     */
    UtcMatches toUtc(const TimeZone &zone, const CivilTime &local);
} // namespace local_time

#endif // LOCAL_TIME_H
