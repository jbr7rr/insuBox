#include <CurrentTimeCodec.h>
#include <CurrentTimeWriter.h>
#include <gtest/gtest.h>
#include <pump/PumpServiceMessages.h>

using namespace bt_cts;

namespace
{
    constexpr time_t VALID_TIME = 1798448400; // 2026-12-28 09:00:00 UTC
    time_t sClock = 0;

    int setClock(time_t time)
    {
        sClock = time;
        return 0;
    }

    int failToSetClock(time_t)
    {
        return -1;
    }

    class CurrentTimeWriterTest : public ::testing::Test
    {
    protected:
        EventDispatcher mDispatcher{};
        int mRequests{0};
        time_t mClockAtRequest{0};

        void SetUp() override
        {
            sClock = 0;
            ASSERT_TRUE(mDispatcher.subscribe<RequestPumpState>([this](const RequestPumpState &) {
                ++mRequests;
                mClockAtRequest = sClock;
            }));
        }
    };
}

TEST_F(CurrentTimeWriterTest, write_Should_TellPumpService_After_TheClockIsSet)
{
    const auto value = encodeCurrentTime(VALID_TIME);
    ASSERT_TRUE(value.has_value());

    EXPECT_EQ(writeCurrentTime(value->data(), value->size(), mDispatcher, setClock), SetTimeResult::OK);

    EXPECT_EQ(sClock, VALID_TIME);
    EXPECT_EQ(mRequests, 1);
    EXPECT_EQ(mClockAtRequest, VALID_TIME);
}

TEST_F(CurrentTimeWriterTest, write_Should_NotTellPumpService_When_TheValueIsRefused)
{
    auto value = encodeCurrentTime(VALID_TIME);
    ASSERT_TRUE(value.has_value());

    EXPECT_EQ(writeCurrentTime(nullptr, value->size(), mDispatcher, setClock), SetTimeResult::WRONG_LENGTH);
    EXPECT_EQ(writeCurrentTime(value->data(), value->size() - 1U, mDispatcher, setClock), SetTimeResult::WRONG_LENGTH);
    (*value)[2] = 13U; // Month
    EXPECT_EQ(writeCurrentTime(value->data(), value->size(), mDispatcher, setClock), SetTimeResult::INVALID_TIME);

    EXPECT_EQ(sClock, 0);
    EXPECT_EQ(mRequests, 0);
}

TEST_F(CurrentTimeWriterTest, write_Should_NotTellPumpService_When_TheClockCannotBeSet)
{
    const auto value = encodeCurrentTime(VALID_TIME);
    ASSERT_TRUE(value.has_value());

    EXPECT_EQ(writeCurrentTime(value->data(), value->size(), mDispatcher, failToSetClock), SetTimeResult::CLOCK_FAILED);
    EXPECT_EQ(writeCurrentTime(value->data(), value->size(), mDispatcher, nullptr), SetTimeResult::CLOCK_FAILED);

    EXPECT_EQ(mRequests, 0);
}
