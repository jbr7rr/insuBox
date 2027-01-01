#include <CurrentTimeCodec.h>
#include <CurrentTimeWriter.h>
#include <cstring>
#include <gtest/gtest.h>
#include <pump/PumpServiceMessages.h>
#include <utils/TimeZonePlaces.h>
#include <vector>

using namespace bt_cts;

namespace
{
    constexpr time_t VALID_TIME = 1798448400; // 2026-12-28 09:00:00 UTC
    constexpr time_t SUMMER = 1814572800;     // 2027-07-03 00:00:00 UTC

    class TestClock final : public IClock
    {
    public:
        time_t mNow{0};

        time_t now() const override
        {
            return mNow;
        }
        int64_t uptimeSeconds() const override
        {
            return 0;
        }
        bool set(time_t time) override
        {
            mNow = time;
            return true;
        }
    };

    class CurrentTimeWriterTest : public ::testing::Test
    {
    protected:
        EventDispatcher mDispatcher{};
        TestClock mClock{};
        bool mClockWorks{true};
        int mRequests{0};
        std::vector<PhoneTimeZone> mZones{};

        void SetUp() override
        {
            ASSERT_TRUE(mDispatcher.subscribe<SetClock>([this](const SetClock &request) {
                ++mRequests;
                if (mClockWorks)
                {
                    (void)mClock.set(request.time);
                }
            }));
            ASSERT_TRUE(mDispatcher.subscribe<PhoneTimeZoneReport>(
                [this](const PhoneTimeZoneReport &report) { mZones.push_back(report.zone); }));
        }
    };

    TimeZoneSetting place(const char *name)
    {
        TimeZoneSetting setting{};
        for (size_t i = 0U; i < TIME_ZONE_PLACES.size(); ++i)
        {
            if (std::strcmp(TIME_ZONE_PLACES[i].name, name) == 0)
            {
                setting.source = TimeZoneSource::PLACE;
                setting.placeIndex = static_cast<uint8_t>(i);
            }
        }
        return setting;
    }
} // namespace

TEST_F(CurrentTimeWriterTest, time_Should_BeSetByPumpService)
{
    const auto value = encodeCurrentTime(VALID_TIME);
    ASSERT_TRUE(value.has_value());

    EXPECT_EQ(writeCurrentTime(value->data(), value->size(), mDispatcher, mClock), SetTimeResult::OK);

    EXPECT_EQ(mClock.now(), VALID_TIME);
    EXPECT_EQ(mRequests, 1);
}

TEST_F(CurrentTimeWriterTest, time_Should_NotReachPumpService_When_TheValueIsRefused)
{
    auto value = encodeCurrentTime(VALID_TIME);
    ASSERT_TRUE(value.has_value());

    EXPECT_EQ(writeCurrentTime(nullptr, value->size(), mDispatcher, mClock), SetTimeResult::WRONG_LENGTH);
    EXPECT_EQ(writeCurrentTime(value->data(), value->size() - 1U, mDispatcher, mClock), SetTimeResult::WRONG_LENGTH);
    (*value)[2] = 13U; // Month
    EXPECT_EQ(writeCurrentTime(value->data(), value->size(), mDispatcher, mClock), SetTimeResult::INVALID_VALUE);

    EXPECT_EQ(mRequests, 0);
}

TEST_F(CurrentTimeWriterTest, phone_Should_GetAnError_When_TheClockCannotBeSet)
{
    const auto value = encodeCurrentTime(VALID_TIME);
    ASSERT_TRUE(value.has_value());
    mClockWorks = false;

    EXPECT_EQ(writeCurrentTime(value->data(), value->size(), mDispatcher, mClock), SetTimeResult::CLOCK_FAILED);
}

TEST_F(CurrentTimeWriterTest, zone_Should_ReachPumpServiceInMinutes)
{
    const std::vector<LocalTimeValue> values = {{4U, 4U}, {static_cast<uint8_t>(-20), 0U}, {42U, 2U}, {56U, 0U}};

    for (const LocalTimeValue &value : values)
    {
        EXPECT_EQ(writeLocalTime(value.data(), value.size(), mDispatcher), SetTimeResult::OK);
    }

    ASSERT_EQ(mZones.size(), 4U);
    EXPECT_EQ(mZones[0].standardOffsetMinutes, 60);
    EXPECT_EQ(mZones[0].dstOffsetMinutes, 60);
    EXPECT_EQ(mZones[1].standardOffsetMinutes, -300);
    EXPECT_EQ(mZones[2].standardOffsetMinutes, 630);
    EXPECT_EQ(mZones[2].dstOffsetMinutes, 30);
    EXPECT_EQ(mZones[3].standardOffsetMinutes, 840);
}

TEST_F(CurrentTimeWriterTest, zone_Should_BeRefused_When_UnknownOrOutOfRange)
{
    const std::vector<LocalTimeValue> values = {
        {0x80U, 0U}, {4U, 255U}, {4U, 1U}, {57U, 0U}, {static_cast<uint8_t>(-49), 0U}, {56U, 4U}};

    for (const LocalTimeValue &value : values)
    {
        EXPECT_EQ(writeLocalTime(value.data(), value.size(), mDispatcher), SetTimeResult::INVALID_VALUE);
    }
    EXPECT_EQ(writeLocalTime(values[0].data(), 1U, mDispatcher), SetTimeResult::WRONG_LENGTH);
    EXPECT_EQ(writeLocalTime(nullptr, 2U, mDispatcher), SetTimeResult::WRONG_LENGTH);

    EXPECT_TRUE(mZones.empty());
}

TEST_F(CurrentTimeWriterTest, zone_Should_BeReadableWithTheCurrentDst)
{
    TimeZoneSetting phone{};
    phone.source = TimeZoneSource::PHONE;
    phone.offsets = PhoneTimeZone{-300, 60};

    EXPECT_EQ(encodeLocalTime(place("Europe/Amsterdam"), VALID_TIME), (LocalTimeValue{4U, 0U}));
    EXPECT_EQ(encodeLocalTime(place("Europe/Amsterdam"), SUMMER), (LocalTimeValue{4U, 4U}));
    EXPECT_EQ(encodeLocalTime(phone, VALID_TIME), (LocalTimeValue{static_cast<uint8_t>(-20), 4U}));
    EXPECT_EQ(encodeLocalTime(TimeZoneSetting{}, VALID_TIME), (LocalTimeValue{0x80U, 0xFFU}));
}

TEST_F(CurrentTimeWriterTest, currentTime_Should_EncodeLocalTimeAndAdjustReason)
{
    const TimeZoneSetting amsterdam = place("Europe/Amsterdam");
    // 2026-12-28 09:00:00 UTC -> 10:00:00 CET (+1h)
    const auto winter = encodeCurrentTime(VALID_TIME, amsterdam, 0x01U);
    ASSERT_TRUE(winter.has_value());
    EXPECT_EQ((*winter)[4], 10U);
    EXPECT_EQ((*winter)[9], 0x01U);

    // 2027-07-03 00:00:00 UTC -> 02:00:00 CEST (+2h)
    const auto summer = encodeCurrentTime(SUMMER, amsterdam, 0x09U);
    ASSERT_TRUE(summer.has_value());
    EXPECT_EQ((*summer)[4], 2U);
    EXPECT_EQ((*summer)[9], 0x09U);

    // Unknown time zone falls back to UTC.
    const auto utc = encodeCurrentTime(VALID_TIME, TimeZoneSetting{}, 0x00U);
    ASSERT_TRUE(utc.has_value());
    EXPECT_EQ((*utc)[4], 9U);
    EXPECT_EQ((*utc)[9], 0x00U);
}

TEST_F(CurrentTimeWriterTest, writeCurrentTime_Should_ConvertLocalTimeToUtc)
{
    const TimeZoneSetting amsterdam = place("Europe/Amsterdam");
    // Encode 2026-12-28 10:00:00 CET (local) -> should set clock to 09:00:00 UTC.
    const auto localValue = encodeCurrentTime(VALID_TIME + 3600);
    ASSERT_TRUE(localValue.has_value());

    EXPECT_EQ(writeCurrentTime(localValue->data(), localValue->size(), mDispatcher, mClock, amsterdam),
              SetTimeResult::OK);
    EXPECT_EQ(mClock.now(), VALID_TIME);
}

TEST_F(CurrentTimeWriterTest, writeCurrentTime_Should_RejectNonexistentDstGapTime)
{
    const TimeZoneSetting amsterdam = place("Europe/Amsterdam");
    // 2027-03-28 02:30:00 CET does not exist (spring-forward gap 02:00 -> 03:00).
    const CurrentTimeValue gapValue = {0xEB, 0x07, 3, 28, 2, 30, 0, 7, 0, 0};

    EXPECT_EQ(writeCurrentTime(gapValue.data(), gapValue.size(), mDispatcher, mClock, amsterdam),
              SetTimeResult::INVALID_VALUE);
    EXPECT_EQ(mRequests, 0);
}

TEST_F(CurrentTimeWriterTest, writeCurrentTime_Should_PreserveDstOccurrenceOnRepeatedHourRoundTrip)
{
    const TimeZoneSetting amsterdam = place("Europe/Amsterdam");
    // 2027-10-31 02:30:00 occurs twice in Europe/Amsterdam:
    //   first  (CEST, +02:00): 2027-10-31 00:30:00 UTC (1824942600)
    //   second (CET,  +01:00): 2027-10-31 01:30:00 UTC (1824946200)
    constexpr time_t FIRST_OCCURRENCE_UTC = 1824942600;
    constexpr time_t SECOND_OCCURRENCE_UTC = 1824946200;

    // First occurrence round-trip stays on CEST (+02:00).
    mClock.mNow = FIRST_OCCURRENCE_UTC;
    const auto firstLocal = encodeCurrentTime(FIRST_OCCURRENCE_UTC, amsterdam);
    ASSERT_TRUE(firstLocal.has_value());
    EXPECT_EQ(writeCurrentTime(firstLocal->data(), firstLocal->size(), mDispatcher, mClock, amsterdam),
              SetTimeResult::OK);
    EXPECT_EQ(mClock.now(), FIRST_OCCURRENCE_UTC);

    // Second occurrence round-trip stays on CET (+01:00).
    mClock.mNow = SECOND_OCCURRENCE_UTC;
    const auto secondLocal = encodeCurrentTime(SECOND_OCCURRENCE_UTC, amsterdam);
    ASSERT_TRUE(secondLocal.has_value());
    EXPECT_EQ(firstLocal, secondLocal);
    EXPECT_EQ(writeCurrentTime(secondLocal->data(), secondLocal->size(), mDispatcher, mClock, amsterdam),
              SetTimeResult::OK);
    EXPECT_EQ(mClock.now(), SECOND_OCCURRENCE_UTC);
}
