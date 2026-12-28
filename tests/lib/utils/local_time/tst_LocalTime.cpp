#include "TimeZoneChanges.h"
#include <cstring>
#include <gtest/gtest.h>
#include <utils/LocalTime.h>
#include <utils/TimeZonePlaces.h>

namespace
{
    constexpr int32_t MINUTE = 60;
    constexpr int32_t HOUR = 3600;

    const TimeZone &zoneOf(const char *name)
    {
        for (const TimeZonePlace &place : TIME_ZONE_PLACES)
        {
            if (std::strcmp(place.name, name) == 0)
            {
                return place.zone;
            }
        }
        ADD_FAILURE() << "Unknown place " << name;
        return TIME_ZONE_PLACES[0].zone;
    }

    time_t utc(int32_t year, uint8_t month, uint8_t day, uint8_t hour, uint8_t minute = 0U)
    {
        return local_time::toUtc(TimeZone{}, CivilTime{year, month, day, hour, minute, 0U}).first;
    }

    void expectCivil(const CivilTime &actual, const CivilTime &expected)
    {
        EXPECT_EQ(actual.year, expected.year);
        EXPECT_EQ(actual.month, expected.month);
        EXPECT_EQ(actual.day, expected.day);
        EXPECT_EQ(actual.hour, expected.hour);
        EXPECT_EQ(actual.minute, expected.minute);
        EXPECT_EQ(actual.second, expected.second);
    }
} // namespace

TEST(LocalTimeTest, everyPlace_Should_MatchTheIanaDatabase_Until2100)
{
    ASSERT_EQ(EXPECTED_PLACES.size(), TIME_ZONE_PLACES.size());
    for (size_t i = 0U; i < TIME_ZONE_PLACES.size(); ++i)
    {
        const TimeZonePlace &place = TIME_ZONE_PLACES[i];
        const ExpectedPlace &expected = EXPECTED_PLACES[i];
        SCOPED_TRACE(place.name);
        ASSERT_STREQ(place.name, expected.name);
        int32_t offset = expected.firstOffsetMinutes * MINUTE;
        time_t now = EXPECTED_FROM;
        ASSERT_EQ(local_time::offsetSeconds(place.zone, now), offset);

        if (expected.changeSet < 0)
        {
            EXPECT_EQ(local_time::nextOffsetChange(place.zone, now), 0);
            EXPECT_EQ(local_time::offsetSeconds(place.zone, EXPECTED_UNTIL - 1), offset);
            continue;
        }
        for (const ExpectedChange &change : EXPECTED_CHANGES[static_cast<size_t>(expected.changeSet)])
        {
            ASSERT_EQ(local_time::nextOffsetChange(place.zone, now), change.time);
            ASSERT_EQ(local_time::offsetSeconds(place.zone, change.time - 1), offset);
            offset = change.offsetMinutes * MINUTE;
            ASSERT_EQ(local_time::offsetSeconds(place.zone, change.time), offset);
            now = change.time;
        }
        EXPECT_GE(local_time::nextOffsetChange(place.zone, now), EXPECTED_UNTIL);
    }
}

TEST(LocalTimeTest, places_Should_HaveValidOffsetsAndLabels)
{
    for (const TimeZonePlace &place : TIME_ZONE_PLACES)
    {
        SCOPED_TRACE(place.name);
        EXPECT_GE(place.zone.standardOffsetMinutes, TimeZone::MIN_OFFSET_MINUTES);
        EXPECT_LE(place.zone.standardOffsetMinutes + place.zone.dstShiftMinutes, TimeZone::MAX_OFFSET_MINUTES);
        EXPECT_EQ(place.zone.standardOffsetMinutes % TimeZone::OFFSET_STEP_MINUTES, 0);
        EXPECT_LE(std::strlen(place.label), 24U);
        EXPECT_LT(std::strlen(place.name), 32U);
    }
}

TEST(LocalTimeTest, fromUtc_Should_ShowSkippedHour_When_DstStartsInAmsterdam)
{
    const TimeZone &zone = zoneOf("Europe/Amsterdam");
    const time_t change = utc(2027, 3U, 28U, 1U);

    expectCivil(local_time::fromUtc(zone, change - 1), CivilTime{2027, 3U, 28U, 1U, 59U, 59U});
    expectCivil(local_time::fromUtc(zone, change), CivilTime{2027, 3U, 28U, 3U, 0U, 0U});
}

TEST(LocalTimeTest, toUtc_Should_FindNoTime_When_TheClockSkipsIt)
{
    const TimeZone &zone = zoneOf("Europe/Amsterdam");

    EXPECT_EQ(local_time::toUtc(zone, CivilTime{2027, 3U, 28U, 2U, 30U, 0U}).count, 0U);
    EXPECT_EQ(local_time::toUtc(zone, CivilTime{2027, 3U, 28U, 1U, 59U, 0U}).count, 1U);
    EXPECT_EQ(local_time::toUtc(zone, CivilTime{2027, 3U, 28U, 3U, 0U, 0U}).count, 1U);
}

TEST(LocalTimeTest, toUtc_Should_FindBothTimes_When_TheClockShowsItTwice)
{
    const UtcMatches amsterdam = local_time::toUtc(zoneOf("Europe/Amsterdam"), CivilTime{2027, 10U, 31U, 2U, 30U, 0U});
    const UtcMatches auckland = local_time::toUtc(zoneOf("Pacific/Auckland"), CivilTime{2027, 4U, 4U, 2U, 30U, 0U});

    ASSERT_EQ(amsterdam.count, 2U);
    EXPECT_EQ(amsterdam.first, utc(2027, 10U, 31U, 0U, 30U));
    EXPECT_EQ(amsterdam.second, utc(2027, 10U, 31U, 1U, 30U));
    ASSERT_EQ(auckland.count, 2U);
    EXPECT_EQ(auckland.second - auckland.first, HOUR);
}

TEST(LocalTimeTest, toUtc_Should_UndoFromUtc_ForEveryPlace)
{
    for (const TimeZonePlace &place : TIME_ZONE_PLACES)
    {
        SCOPED_TRACE(place.name);
        for (time_t now = utc(2028, 1U, 1U, 0U, 7U); now < utc(2029, 1U, 1U, 0U); now += 7 * HOUR)
        {
            const UtcMatches matches = local_time::toUtc(place.zone, local_time::fromUtc(place.zone, now));
            ASSERT_GE(matches.count, 1U);
            ASSERT_TRUE(matches.first == now || matches.second == now);
        }
    }
}

TEST(LocalTimeTest, toUtc_Should_RefuseInvalidDates)
{
    const TimeZone zone{};

    EXPECT_EQ(local_time::toUtc(zone, CivilTime{2027, 2U, 29U, 0U, 0U, 0U}).count, 0U);
    EXPECT_EQ(local_time::toUtc(zone, CivilTime{2028, 2U, 29U, 0U, 0U, 0U}).count, 1U);
    EXPECT_EQ(local_time::toUtc(zone, CivilTime{2027, 13U, 1U, 0U, 0U, 0U}).count, 0U);
    EXPECT_EQ(local_time::toUtc(zone, CivilTime{2027, 0U, 1U, 0U, 0U, 0U}).count, 0U);
    EXPECT_EQ(local_time::toUtc(zone, CivilTime{2027, 1U, 0U, 0U, 0U, 0U}).count, 0U);
    EXPECT_EQ(local_time::toUtc(zone, CivilTime{2027, 1U, 1U, 24U, 0U, 0U}).count, 0U);
    EXPECT_EQ(local_time::toUtc(zone, CivilTime{1969, 1U, 1U, 0U, 0U, 0U}).count, 0U);
    EXPECT_EQ(local_time::daysInMonth(2027, 0U), 0U);
    EXPECT_EQ(local_time::daysInMonth(2100, 2U), 28U);
}

TEST(LocalTimeTest, dayNumber_Should_ChangeAtLocalMidnight)
{
    const TimeZone &zone = zoneOf("Asia/Kolkata"); // UTC+5:30
    const time_t midnight = utc(2027, 6U, 1U, 18U, 30U);

    EXPECT_EQ(local_time::dayNumber(zone, midnight), local_time::dayNumber(zone, midnight - 1) + 1);
    EXPECT_EQ(local_time::dayNumber(zone, midnight + local_time::SECONDS_PER_DAY - 1),
              local_time::dayNumber(zone, midnight));
    EXPECT_EQ(local_time::dayNumber(zoneOf("Pacific/Honolulu"), 0), 0);
}
