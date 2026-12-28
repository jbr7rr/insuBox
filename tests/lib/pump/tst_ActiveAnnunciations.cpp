#include <gtest/gtest.h>
#include <pump/ActiveAnnunciations.h>

namespace
{
    // Eight active annunciations: a full list. Battery Full is the least serious.
    ActiveAnnunciations fullList()
    {
        ActiveAnnunciations list{};
        for (const AnnunciationType type :
             {AnnunciationType::RESERVOIR_LOW, AnnunciationType::BATTERY_FULL, AnnunciationType::BATTERY_LOW,
              AnnunciationType::TBR_OVER, AnnunciationType::TBR_CANCELED, AnnunciationType::BOLUS_CANCELED,
              AnnunciationType::MAX_DELIVERY, AnnunciationType::DATE_TIME_ISSUE})
        {
            list.updateAnnunciation(type, false);
        }
        return list;
    }
} // namespace

TEST(ActiveAnnunciationsTest, update_Should_ReplaceLeastSerious_When_ListIsFull)
{
    // arrange
    ActiveAnnunciations list = fullList();
    ASSERT_EQ(list.activeAnnunciationCount, ActiveAnnunciations::MAX_ACTIVE_ANNUNCIATIONS);

    // act
    list.updateAnnunciation(AnnunciationType::OCCLUSION_DETECTED, false);

    // assert
    EXPECT_TRUE(list.hasAnnunciation(AnnunciationType::OCCLUSION_DETECTED));
    EXPECT_FALSE(list.hasAnnunciation(AnnunciationType::BATTERY_FULL));
    EXPECT_TRUE(list.hasAnnunciation(AnnunciationType::RESERVOIR_LOW));
    ASSERT_TRUE(list.highestUnacknowledgedIndex().has_value());
    EXPECT_EQ(list.activeAnnunciations[*list.highestUnacknowledgedIndex()], AnnunciationType::OCCLUSION_DETECTED);
}

TEST(ActiveAnnunciationsTest, update_Should_KeepList_When_NewOneIsLessSerious)
{
    ActiveAnnunciations list = fullList();
    list.updateAnnunciation(AnnunciationType::BATTERY_FULL, true);
    list.updateAnnunciation(AnnunciationType::BATTERY_MEDIUM, false);
    list.updateAnnunciation(AnnunciationType::BATTERY_FULL, false);
    EXPECT_TRUE(list.hasAnnunciation(AnnunciationType::BATTERY_MEDIUM));
    EXPECT_FALSE(list.hasAnnunciation(AnnunciationType::BATTERY_FULL));
}

TEST(ActiveAnnunciationsTest, remove_Should_KeepAcknowledgementAndSequenceWithTheirAnnunciation)
{
    // arrange
    ActiveAnnunciations list{};
    list.updateAnnunciation(AnnunciationType::BATTERY_LOW, false);
    list.updateAnnunciation(AnnunciationType::RESERVOIR_LOW, false);
    list.updateAnnunciation(AnnunciationType::OCCLUSION_DETECTED, false);
    ASSERT_TRUE(list.acknowledgeAnnunciation(AnnunciationType::OCCLUSION_DETECTED));

    // act
    list.updateAnnunciation(AnnunciationType::BATTERY_LOW, true);

    // assert
    EXPECT_TRUE(list.isAnnunciationAcknowledged(AnnunciationType::OCCLUSION_DETECTED));
    EXPECT_FALSE(list.isAnnunciationAcknowledged(AnnunciationType::RESERVOIR_LOW));
    EXPECT_EQ(list.annunciationSequence[0], 1U);
    EXPECT_EQ(list.annunciationSequence[1], 2U);
}

TEST(ActiveAnnunciationsTest, acknowledge_Should_RemoveNoticesAndKeepConditions)
{
    ActiveAnnunciations list{};
    list.updateAnnunciation(AnnunciationType::TBR_OVER, false);
    list.updateAnnunciation(AnnunciationType::BATTERY_LOW, false);
    EXPECT_TRUE(list.acknowledgeAnnunciation(AnnunciationType::TBR_OVER));
    EXPECT_TRUE(list.acknowledgeAnnunciation(AnnunciationType::BATTERY_LOW));
    EXPECT_FALSE(list.acknowledgeAnnunciation(AnnunciationType::OCCLUSION_DETECTED));
    EXPECT_FALSE(list.hasAnnunciation(AnnunciationType::TBR_OVER));
    EXPECT_TRUE(list.hasAnnunciation(AnnunciationType::BATTERY_LOW));
    EXPECT_FALSE(list.highestUnacknowledgedIndex().has_value());
}
