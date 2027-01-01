#include "CurrentTimeCodec.h"

#include <gtest/gtest.h>

using namespace bt_cts;

namespace
{
    // 2027-01-03 09:30:15 UTC, a Sunday.
    constexpr time_t SUNDAY = 1798968615;
    constexpr CurrentTimeValue SUNDAY_VALUE = {0xEB, 0x07, 1, 3, 9, 30, 15, 7, 0, 0};

    CurrentTimeValue withDate(uint16_t year, uint8_t month, uint8_t day)
    {
        CurrentTimeValue value = SUNDAY_VALUE;
        value[0] = static_cast<uint8_t>(year & 0xFFU);
        value[1] = static_cast<uint8_t>(year >> 8U);
        value[2] = month;
        value[3] = day;
        return value;
    }

    bool isAccepted(const CurrentTimeValue &value)
    {
        return decodeCurrentTime(value.data(), value.size()).has_value();
    }
}

TEST(CurrentTimeCodecTest, encode_Should_SendSundayAsSeven)
{
    const auto value = encodeCurrentTime(SUNDAY);
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(*value, SUNDAY_VALUE);
}

TEST(CurrentTimeCodecTest, encode_Should_SendMondayAsOne)
{
    const auto value = encodeCurrentTime(SUNDAY + 24 * 60 * 60);
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ((*value)[7], 1U);
}

TEST(CurrentTimeCodecTest, encode_Should_SetAdjustReasonByte)
{
    constexpr uint8_t REASON = 0x05U;
    const auto value = encodeCurrentTime(SUNDAY, REASON);
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ((*value)[9], REASON);
}

TEST(CurrentTimeCodecTest, decode_Should_ReturnUnixTime)
{
    const auto time = decodeCurrentTime(SUNDAY_VALUE.data(), SUNDAY_VALUE.size());
    ASSERT_TRUE(time.has_value());
    EXPECT_EQ(*time, SUNDAY);
}

TEST(CurrentTimeCodecTest, decode_Should_RefuseWrongLengthAndNull)
{
    EXPECT_FALSE(decodeCurrentTime(nullptr, CURRENT_TIME_LEN).has_value());
    EXPECT_FALSE(decodeCurrentTime(SUNDAY_VALUE.data(), CURRENT_TIME_LEN - 1U).has_value());
    EXPECT_FALSE(decodeCurrentTime(SUNDAY_VALUE.data(), CURRENT_TIME_LEN + 1U).has_value());
}

TEST(CurrentTimeCodecTest, decode_Should_CheckTheCalendar)
{
    EXPECT_TRUE(isAccepted(withDate(MIN_YEAR, 1, 1)));
    EXPECT_TRUE(isAccepted(withDate(MAX_YEAR, 12, 31)));
    EXPECT_TRUE(isAccepted(withDate(2028, 2, 29)));

    EXPECT_FALSE(isAccepted(withDate(MIN_YEAR - 1U, 12, 31)));
    EXPECT_FALSE(isAccepted(withDate(MAX_YEAR + 1U, 1, 1)));
    EXPECT_FALSE(isAccepted(withDate(2027, 2, 29)));
    EXPECT_FALSE(isAccepted(withDate(2027, 4, 31)));
    EXPECT_FALSE(isAccepted(withDate(2027, 0, 1)));
    EXPECT_FALSE(isAccepted(withDate(2027, 13, 1)));
    EXPECT_FALSE(isAccepted(withDate(2027, 1, 0)));
}

TEST(CurrentTimeCodecTest, decode_Should_RefuseImpossibleClockTimes)
{
    constexpr std::array<std::pair<size_t, uint8_t>, 3> TOO_LARGE = {{{4U, 24U}, {5U, 60U}, {6U, 60U}}};
    for (const auto &[index, limit] : TOO_LARGE)
    {
        CurrentTimeValue value = SUNDAY_VALUE;
        value[index] = limit;
        EXPECT_FALSE(isAccepted(value));
        value[index] = static_cast<uint8_t>(limit - 1U);
        EXPECT_TRUE(isAccepted(value));
    }
}
