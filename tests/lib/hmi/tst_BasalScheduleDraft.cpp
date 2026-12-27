#include <cmath>
#include <gtest/gtest.h>
#include <hmi/BasalScheduleDraft.h>

TEST(BasalScheduleDraftTest, defaultConstruct_Should_HaveSingleMidnightZeroSegment)
{
    // Arrange & Act
    BasalScheduleDraft draft{};

    // Assert
    EXPECT_EQ(draft.segmentCount(), 1U);
    EXPECT_EQ(draft.segmentStartHour(0U), 0U);
    EXPECT_EQ(draft.segmentEndHour(0U), 24U);
    EXPECT_FLOAT_EQ(draft.segmentRateUph(0U), 0.0f);
    EXPECT_FLOAT_EQ(draft.totalDailyBasalUnits(), 0.0f);
    EXPECT_TRUE(draft.isValid(5.0f));
}

TEST(BasalScheduleDraftTest, loadFrom_Should_NormalizeAndFallbackWhenEmpty)
{
    // Arrange
    BasalScheduleDraft draft{};
    BasalProfile empty{};

    // Act
    draft.loadFrom(empty);

    // Assert
    EXPECT_EQ(draft.segmentCount(), 1U);
    EXPECT_EQ(draft.segmentStartHour(0U), 0U);

    // Arrange — unsorted / non-zero-first profile
    BasalProfile live{};
    live.segmentCount = 3U;
    live.segments[0] = BasalSegment{720U, 1.00f};
    live.segments[1] = BasalSegment{0U, 0.50f};
    live.segments[2] = BasalSegment{360U, 0.80f};

    // Act
    draft.loadFrom(live);

    // Assert — sorted ascending by hour with exact TDB: 6*0.5 + 6*0.8 + 12*1.0 = 19.8 U
    ASSERT_EQ(draft.segmentCount(), 3U);
    EXPECT_EQ(draft.segmentStartHour(0U), 0U);
    EXPECT_EQ(draft.segmentEndHour(0U), 6U);
    EXPECT_FLOAT_EQ(draft.segmentRateUph(0U), 0.50f);
    EXPECT_EQ(draft.segmentStartHour(1U), 6U);
    EXPECT_EQ(draft.segmentEndHour(1U), 12U);
    EXPECT_FLOAT_EQ(draft.segmentRateUph(1U), 0.80f);
    EXPECT_EQ(draft.segmentStartHour(2U), 12U);
    EXPECT_EQ(draft.segmentEndHour(2U), 24U);
    EXPECT_FLOAT_EQ(draft.segmentRateUph(2U), 1.00f);
    EXPECT_NEAR(draft.totalDailyBasalUnits(), 19.8f, 0.001f);
}

TEST(BasalScheduleDraftTest, addUpdateDelete_Should_MaintainSortOrderAndRejectDuplicates)
{
    // Arrange
    BasalScheduleDraft draft{};
    ASSERT_TRUE(draft.updateSegment(0U, 0U, 0.60f));

    // Act — insert out of order
    uint8_t idx18 = 0U;
    uint8_t idx6 = 0U;
    EXPECT_TRUE(draft.addSegment(18U, 0.70f, &idx18));
    EXPECT_EQ(idx18, 1U);
    EXPECT_TRUE(draft.addSegment(6U, 0.90f, &idx6));
    EXPECT_EQ(idx6, 1U);

    // Assert — duplicate hour and invalid inputs rejected
    EXPECT_FALSE(draft.addSegment(6U, 1.00f));
    EXPECT_FALSE(draft.addSegment(24U, 1.00f));
    EXPECT_FALSE(draft.addSegment(10U, -0.10f));
    EXPECT_FALSE(draft.addSegment(10U, NAN));

    // Assert — segment 0 cannot move away from 00:00 or be deleted
    EXPECT_FALSE(draft.updateSegment(0U, 2U, 0.60f));
    EXPECT_FALSE(draft.deleteSegment(0U));

    // Act — move 18:00 segment before 06:00 (to 03:00) and verify re-sorting
    uint8_t movedIdx = 0U;
    EXPECT_TRUE(draft.updateSegment(2U, 3U, 0.75f, &movedIdx));
    EXPECT_EQ(movedIdx, 1U);
    EXPECT_EQ(draft.segmentStartHour(1U), 3U);
    EXPECT_FLOAT_EQ(draft.segmentRateUph(1U), 0.75f);
    EXPECT_EQ(draft.segmentStartHour(2U), 6U);

    // Act — delete middle segment
    EXPECT_TRUE(draft.deleteSegment(1U));
    ASSERT_EQ(draft.segmentCount(), 2U);
    EXPECT_EQ(draft.segmentStartHour(0U), 0U);
    EXPECT_EQ(draft.segmentStartHour(1U), 6U);
    EXPECT_NEAR(draft.totalDailyBasalUnits(), (6.0f * 0.60f) + (18.0f * 0.90f), 0.001f);
}

TEST(BasalScheduleDraftTest, nextAvailableHour_Should_FillAll24HoursThenReturnNullopt)
{
    // Arrange
    BasalScheduleDraft draft{};
    EXPECT_EQ(draft.nextAvailableHour(), 12U);

    // Act — add remaining 23 hours
    for (uint8_t i = 1U; i < BasalScheduleDraft::HOURS_PER_DAY; ++i)
    {
        const auto next = draft.nextAvailableHour();
        ASSERT_TRUE(next.has_value());
        ASSERT_TRUE(draft.addSegment(*next, 0.50f));
    }

    // Assert — full 24 segments, no hours left
    EXPECT_EQ(draft.segmentCount(), 24U);
    EXPECT_FALSE(draft.nextAvailableHour().has_value());
    EXPECT_FALSE(draft.addSegment(1U, 0.50f));
    EXPECT_NEAR(draft.totalDailyBasalUnits(), 11.50f, 0.001f); // 00:00 is 0.00 U/h, hours 1..23 are 0.50 U/h
}

TEST(BasalScheduleDraftTest, isValidAndIsDirty_Should_DetectLimitViolationsAndEdits)
{
    // Arrange
    BasalProfile live{};
    live.segmentCount = 2U;
    live.segments[0] = BasalSegment{0U, 0.75f};
    live.segments[1] = BasalSegment{720U, 1.00f};

    BasalScheduleDraft draft{};
    draft.loadFrom(live);

    // Assert — initially clean and valid
    EXPECT_FALSE(draft.isDirty(live));
    EXPECT_TRUE(draft.isValid(5.0f));

    // Act — raise segment 1 above maxBasalRateUph
    ASSERT_TRUE(draft.updateSegment(1U, 12U, 6.00f));

    // Assert — dirty and fails validation against 5.0 U/h cap
    EXPECT_TRUE(draft.isDirty(live));
    EXPECT_FALSE(draft.isValid(5.0f));
    EXPECT_TRUE(draft.isValid(10.0f));
}

TEST(BasalScheduleDraftTest, loadFrom_Should_PreserveMinuteResolutionProfileReadOnly)
{
    // Arrange — valid minute-resolution profile with two starts in the 06:xx hour
    BasalProfile minuteProfile{};
    minuteProfile.segmentCount = 3U;
    minuteProfile.segments[0] = BasalSegment{0U, 1.0f};   // 00:00..06:00 -> 6.0 h * 1.0 = 6.00 U
    minuteProfile.segments[1] = BasalSegment{360U, 2.0f}; // 06:00..06:30 -> 0.5 h * 2.0 = 1.00 U
    minuteProfile.segments[2] = BasalSegment{390U, 0.5f}; // 06:30..24:00 -> 17.5 h * 0.5 = 8.75 U

    BasalScheduleDraft draft{};

    // Act
    draft.loadFrom(minuteProfile);

    // Assert — all 3 segments preserved verbatim, exact TDB = 15.75 U, mutations blocked
    EXPECT_TRUE(draft.isReadOnly());
    EXPECT_FALSE(draft.isDirty(minuteProfile));
    ASSERT_EQ(draft.segmentCount(), 3U);
    EXPECT_EQ(draft.segmentStartMinute(0U), 0U);
    EXPECT_EQ(draft.segmentEndMinute(0U), 360U);
    EXPECT_EQ(draft.segmentStartMinute(1U), 360U);
    EXPECT_EQ(draft.segmentEndMinute(1U), 390U);
    EXPECT_EQ(draft.segmentStartMinute(2U), 390U);
    EXPECT_EQ(draft.segmentEndMinute(2U), 1440U);
    EXPECT_NEAR(draft.totalDailyBasalUnits(), 15.75f, 0.001f);
    EXPECT_FALSE(draft.addSegment(12U, 1.0f));
    EXPECT_FALSE(draft.updateSegment(0U, 0U, 1.5f));
    EXPECT_FALSE(draft.deleteSegment(1U));
    EXPECT_FALSE(draft.nextAvailableHour().has_value());
}
