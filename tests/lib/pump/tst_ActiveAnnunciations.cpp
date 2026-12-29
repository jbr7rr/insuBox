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

TEST(ActiveAnnunciationsTest, snooze_Should_ExcludeFromPendingUntilClearedOrAcknowledged)
{
    // Arrange
    ActiveAnnunciations list{};
    list.updateAnnunciation(AnnunciationType::OCCLUSION_DETECTED, false);
    list.updateAnnunciation(AnnunciationType::BATTERY_LOW, false);

    // Act & Assert — snoozing OCCLUSION lets BATTERY_LOW surface as highest pending
    EXPECT_TRUE(list.setAnnunciationSnoozed(AnnunciationType::OCCLUSION_DETECTED, true));
    EXPECT_FALSE(list.setAnnunciationSnoozed(AnnunciationType::OCCLUSION_DETECTED, true));
    EXPECT_TRUE(list.isAnnunciationSnoozed(AnnunciationType::OCCLUSION_DETECTED));
    ASSERT_TRUE(list.highestUnacknowledgedIndex(true).has_value());
    EXPECT_EQ(list.activeAnnunciations[*list.highestUnacknowledgedIndex(true)], AnnunciationType::BATTERY_LOW);

    // Act & Assert — acknowledging BATTERY_LOW leaves snoozed OCCLUSION when excludeSnoozed=false
    EXPECT_TRUE(list.acknowledgeAnnunciation(AnnunciationType::BATTERY_LOW));
    EXPECT_FALSE(list.highestUnacknowledgedIndex(true).has_value());
    ASSERT_TRUE(list.highestUnacknowledgedIndex(false).has_value());
    EXPECT_EQ(list.activeAnnunciations[*list.highestUnacknowledgedIndex(false)], AnnunciationType::OCCLUSION_DETECTED);

    // Act & Assert — acknowledging OCCLUSION clears snoozed state
    EXPECT_TRUE(list.acknowledgeAnnunciation(AnnunciationType::OCCLUSION_DETECTED));
    EXPECT_FALSE(list.isAnnunciationSnoozed(AnnunciationType::OCCLUSION_DETECTED));
}

TEST(ActiveAnnunciationsTest, reconcilePumpState_Should_ClearRecoveredConditionsAndKeepPersistedFaults)
{
    // Arrange — USB-only SYSTEM_ISSUE clears when USB is unplugged
    ActiveAnnunciations list{};
    list.updateAnnunciation(AnnunciationType::SYSTEM_ISSUE, false, true);
    AnnunciationReconcileState recovered{};
    recovered.reservoirAttached = true;
    recovered.reservoirLevelKnown = true;
    recovered.reservoirLevelUnits = 150.0f;
    recovered.primed = true;

    // Act & Assert
    list.reconcilePumpState(recovered);
    EXPECT_FALSE(list.hasAnnunciation(AnnunciationType::SYSTEM_ISSUE));

    // Arrange — RESERVOIR_ISSUE and unlatched RESERVOIR_EMPTY clear on reattach with insulin
    list.updateAnnunciation(AnnunciationType::RESERVOIR_ISSUE, false);
    list.updateAnnunciation(AnnunciationType::RESERVOIR_EMPTY, false);
    list.reconcilePumpState(recovered);
    EXPECT_FALSE(list.hasAnnunciation(AnnunciationType::RESERVOIR_ISSUE));
    EXPECT_FALSE(list.hasAnnunciation(AnnunciationType::RESERVOIR_EMPTY));

    // Arrange — persisted RESERVOIR_EMPTY lockout bit retains RESERVOIR_EMPTY even when level > 0
    list.updateAnnunciation(AnnunciationType::RESERVOIR_EMPTY, false);
    AnnunciationReconcileState emptyLocked = recovered;
    emptyLocked.faultLockout = true;
    emptyLocked.faultLockoutMask = FaultLockoutFlags::RESERVOIR_EMPTY;
    list.reconcilePumpState(emptyLocked);
    EXPECT_TRUE(list.hasAnnunciation(AnnunciationType::RESERVOIR_EMPTY));

    // Arrange — non-USB reboot SYSTEM_ISSUE survives reconcile until explicitly acknowledged
    ActiveAnnunciations reboot{};
    reboot.updateAnnunciation(AnnunciationType::SYSTEM_ISSUE, false, false);
    reboot.reconcilePumpState(recovered);
    EXPECT_TRUE(reboot.hasAnnunciation(AnnunciationType::SYSTEM_ISSUE));
    EXPECT_TRUE(reboot.acknowledgeAnnunciation(AnnunciationType::SYSTEM_ISSUE, true));
    EXPECT_FALSE(reboot.hasAnnunciation(AnnunciationType::SYSTEM_ISSUE));
}
