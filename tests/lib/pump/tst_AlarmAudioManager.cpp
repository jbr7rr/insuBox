#include <gtest/gtest.h>
#include <pump/AlarmAudioManager.h>

TEST(AlarmAudioManagerTest, ClassifiesCriticalWarningAndInfoAnnunciations)
{
    // Act & Assert — CRITICAL tier
    EXPECT_EQ(AlarmAudioManager::classify(AnnunciationType::OCCLUSION_DETECTED), AlarmAudioTier::CRITICAL);
    EXPECT_EQ(AlarmAudioManager::classify(AnnunciationType::MECHANICAL_ISSUE), AlarmAudioTier::CRITICAL);
    EXPECT_EQ(AlarmAudioManager::classify(AnnunciationType::SYSTEM_ISSUE), AlarmAudioTier::CRITICAL);
    EXPECT_EQ(AlarmAudioManager::classify(AnnunciationType::RESERVOIR_EMPTY), AlarmAudioTier::CRITICAL);
    EXPECT_EQ(AlarmAudioManager::classify(AnnunciationType::BATTERY_EMPTY), AlarmAudioTier::CRITICAL);
    EXPECT_EQ(AlarmAudioManager::classify(AnnunciationType::RESERVOIR_ISSUE), AlarmAudioTier::CRITICAL);
    EXPECT_EQ(AlarmAudioManager::classify(AnnunciationType::INFUSION_SET_DETACHED), AlarmAudioTier::CRITICAL);

    // Act & Assert — WARNING tier
    EXPECT_EQ(AlarmAudioManager::classify(AnnunciationType::RESERVOIR_LOW), AlarmAudioTier::WARNING);
    EXPECT_EQ(AlarmAudioManager::classify(AnnunciationType::DATE_TIME_ISSUE), AlarmAudioTier::WARNING);
    EXPECT_EQ(AlarmAudioManager::classify(AnnunciationType::PRIMING_ISSUE), AlarmAudioTier::WARNING);
    EXPECT_EQ(AlarmAudioManager::classify(AnnunciationType::MAX_DELIVERY), AlarmAudioTier::WARNING);
    EXPECT_EQ(AlarmAudioManager::classify(AnnunciationType::BATTERY_LOW), AlarmAudioTier::WARNING);
    EXPECT_EQ(AlarmAudioManager::classify(AnnunciationType::INFUSION_SET_INCOMPLETE), AlarmAudioTier::WARNING);
    EXPECT_EQ(AlarmAudioManager::classify(AnnunciationType::POWER_SOURCE_INSUFFICIENT), AlarmAudioTier::WARNING);
    EXPECT_EQ(AlarmAudioManager::classify(AnnunciationType::TEMPERATURE), AlarmAudioTier::WARNING);
    EXPECT_EQ(AlarmAudioManager::classify(AnnunciationType::AIR_PRESSURE_OUT_OF_RANGE), AlarmAudioTier::WARNING);

    // Act & Assert — NONE (non-audible info notices)
    EXPECT_EQ(AlarmAudioManager::classify(AnnunciationType::BOLUS_CANCELED), AlarmAudioTier::NONE);
    EXPECT_EQ(AlarmAudioManager::classify(AnnunciationType::TBR_CANCELED), AlarmAudioTier::NONE);
    EXPECT_EQ(AlarmAudioManager::classify(AnnunciationType::TBR_OVER), AlarmAudioTier::NONE);
    EXPECT_EQ(AlarmAudioManager::classify(AnnunciationType::BATTERY_FULL), AlarmAudioTier::NONE);
}

TEST(AlarmAudioManagerTest, CriticalAlarmRepeatsSnoozesForBoundedDurationAndResumes)
{
    // Arrange
    AlarmAudioManager mgr;

    // Act — raise CRITICAL alarm at t=10
    const AlarmAudioAction raised = mgr.onAlarmRaised(AnnunciationType::OCCLUSION_DETECTED, 10);

    // Assert — plays immediately, preempts HMI chimes
    EXPECT_EQ(raised.playTone, AudioTone::CRITICAL_ALARM);
    EXPECT_FALSE(raised.stopTone);
    EXPECT_TRUE(mgr.hasSoundingCriticalAlarm());
    EXPECT_TRUE(mgr.hasActiveCriticalAlarm());
    EXPECT_FALSE(mgr.canPlayHmiChime(AudioTone::HMI_KEY_CLICK));
    EXPECT_FALSE(mgr.canPlayHmiChime(AudioTone::CRITICAL_ALARM));

    // Act — tick before repeat interval (t=14): no repeat yet
    EXPECT_EQ(mgr.tick(14).playTone, AudioTone::NONE);

    // Act — tick at repeat interval (t=15): repeats CRITICAL_ALARM
    EXPECT_EQ(mgr.tick(15).playTone, AudioTone::CRITICAL_ALARM);

    // Act — acknowledge at t=20: stops tone immediately and starts bounded 120s snooze
    const AlarmAudioAction acked = mgr.onAlarmAcknowledged(AnnunciationType::OCCLUSION_DETECTED, 20);

    // Assert — stopped and snoozed, but critical alarm remains active
    EXPECT_TRUE(acked.stopTone);
    EXPECT_FALSE(mgr.hasSoundingCriticalAlarm());
    EXPECT_TRUE(mgr.hasActiveCriticalAlarm());
    EXPECT_TRUE(mgr.canPlayHmiChime(AudioTone::HMI_KEY_CLICK));

    // Act — tick just before snooze expiry (t=139): stays quiet
    EXPECT_EQ(mgr.tick(139).playTone, AudioTone::NONE);

    // Act — tick at snooze expiry (t=140): resumes CRITICAL_ALARM automatically
    const AlarmAudioAction resumed = mgr.tick(140);

    // Assert
    EXPECT_EQ(resumed.playTone, AudioTone::CRITICAL_ALARM);
    EXPECT_TRUE(mgr.hasSoundingCriticalAlarm());
    EXPECT_FALSE(mgr.canPlayHmiChime(AudioTone::HMI_KEY_CLICK));

    // Act — clear alarm: stops buzzer and removes entry
    const AlarmAudioAction cleared = mgr.onAlarmCleared(AnnunciationType::OCCLUSION_DETECTED, 142);

    // Assert
    EXPECT_TRUE(cleared.stopTone);
    EXPECT_FALSE(mgr.hasActiveCriticalAlarm());
    EXPECT_FALSE(mgr.hasAnyTrackedAlarm());
    EXPECT_TRUE(mgr.canPlayHmiChime(AudioTone::HMI_SUCCESS));
}

TEST(AlarmAudioManagerTest, WarningCadencePreemptionAndStepDownFromCritical)
{
    // Arrange
    AlarmAudioManager mgr;

    // Act — raise WARNING at t=100
    const AlarmAudioAction warnRaised = mgr.onAlarmRaised(AnnunciationType::RESERVOIR_LOW, 100);

    // Assert
    EXPECT_EQ(warnRaised.playTone, AudioTone::WARNING_ALARM);
    EXPECT_TRUE(mgr.hasSoundingWarningAlarm());
    EXPECT_FALSE(mgr.canPlayHmiChime(AudioTone::HMI_CONFIRM));
    EXPECT_EQ(mgr.tick(129).playTone, AudioTone::NONE);
    EXPECT_EQ(mgr.tick(130).playTone, AudioTone::WARNING_ALARM);

    // Act — raise CRITICAL at t=135: preempts WARNING
    const AlarmAudioAction critRaised = mgr.onAlarmRaised(AnnunciationType::MECHANICAL_ISSUE, 135);

    // Assert
    EXPECT_EQ(critRaised.playTone, AudioTone::CRITICAL_ALARM);

    // Act — raising another WARNING while CRITICAL is sounding must NOT override CRITICAL
    const AlarmAudioAction warnWhileCrit = mgr.onAlarmRaised(AnnunciationType::DATE_TIME_ISSUE, 136);
    EXPECT_EQ(warnWhileCrit.playTone, AudioTone::NONE);

    // Act — clear CRITICAL while WARNINGs remain unacknowledged: steps down to WARNING_ALARM
    const AlarmAudioAction stepDown = mgr.onAlarmCleared(AnnunciationType::MECHANICAL_ISSUE, 138);
    EXPECT_EQ(stepDown.playTone, AudioTone::WARNING_ALARM);
    EXPECT_FALSE(stepDown.stopTone);

    // Act — acknowledge both warnings: stops tone
    EXPECT_FALSE(mgr.onAlarmAcknowledged(AnnunciationType::RESERVOIR_LOW, 140).stopTone);
    EXPECT_TRUE(mgr.onAlarmAcknowledged(AnnunciationType::DATE_TIME_ISSUE, 141).stopTone);
    EXPECT_FALSE(mgr.hasSoundingWarningAlarm());
    EXPECT_EQ(mgr.tick(200).playTone, AudioTone::NONE);
}

TEST(AlarmAudioManagerTest, CriticalEvictsWarningWhenTrackingTableIsFull)
{
    // Arrange — fill all 8 slots with WARNING alarms
    AlarmAudioManager mgr;
    const AnnunciationType warnings[AlarmAudioManager::MAX_TRACKED_ALARMS] = {
        AnnunciationType::RESERVOIR_LOW,
        AnnunciationType::DATE_TIME_ISSUE,
        AnnunciationType::PRIMING_ISSUE,
        AnnunciationType::MAX_DELIVERY,
        AnnunciationType::BATTERY_LOW,
        AnnunciationType::INFUSION_SET_INCOMPLETE,
        AnnunciationType::POWER_SOURCE_INSUFFICIENT,
        AnnunciationType::TEMPERATURE,
    };
    for (size_t i = 0U; i < AlarmAudioManager::MAX_TRACKED_ALARMS; ++i)
    {
        (void)mgr.onAlarmRaised(warnings[i], static_cast<int64_t>(i));
    }
    ASSERT_EQ(mgr.getTrackedAlarmCount(), AlarmAudioManager::MAX_TRACKED_ALARMS);

    // Act — raise CRITICAL alarm when table is full
    const AlarmAudioAction act = mgr.onAlarmRaised(AnnunciationType::OCCLUSION_DETECTED, 50);

    // Assert — CRITICAL alarm is accepted and sounding
    EXPECT_EQ(act.playTone, AudioTone::CRITICAL_ALARM);
    EXPECT_TRUE(mgr.hasSoundingCriticalAlarm());
    EXPECT_EQ(mgr.getTrackedAlarmCount(), AlarmAudioManager::MAX_TRACKED_ALARMS);
}

TEST(AlarmAudioManagerTest, IgnoresNonAudibleInfoAlarmsAndUnknownClears)
{
    // Arrange
    AlarmAudioManager mgr;

    // Act & Assert
    const AlarmAudioAction info = mgr.onAlarmRaised(AnnunciationType::BOLUS_CANCELED, 10);
    EXPECT_EQ(info.playTone, AudioTone::NONE);
    EXPECT_FALSE(info.stopTone);
    EXPECT_FALSE(mgr.hasAnyTrackedAlarm());

    EXPECT_FALSE(mgr.onAlarmCleared(AnnunciationType::OCCLUSION_DETECTED, 11).stopTone);
    EXPECT_FALSE(mgr.onAlarmAcknowledged(AnnunciationType::OCCLUSION_DETECTED, 12).stopTone);
    EXPECT_FALSE(mgr.canPlayHmiChime(AudioTone::NONE));
    EXPECT_FALSE(mgr.canPlayHmiChime(AudioTone::WARNING_ALARM));
    EXPECT_TRUE(mgr.canPlayHmiChime(AudioTone::HMI_WELCOME));
}

TEST(AlarmAudioManagerTest, snooze_Should_EndByItself_ForEveryTier)
{
    for (const auto &[type, tone] : {std::pair{AnnunciationType::OCCLUSION_DETECTED, AudioTone::CRITICAL_ALARM},
                                     std::pair{AnnunciationType::RESERVOIR_LOW, AudioTone::WARNING_ALARM}})
    {
        // Arrange
        AlarmAudioManager mgr;
        (void)mgr.onAlarmRaised(type, 0);

        // Act and assert
        EXPECT_TRUE(mgr.onAlarmSnoozed(type, 10).stopTone);
        EXPECT_FALSE(mgr.onAlarmSnoozed(type, 100).stopTone); // Does not make it longer
        EXPECT_EQ(mgr.tick(129).playTone, AudioTone::NONE);
        EXPECT_EQ(mgr.tick(130).playTone, tone);
    }
}

TEST(AlarmAudioManagerTest, acknowledge_Should_SilenceASnoozedWarningForGood)
{
    AlarmAudioManager mgr;
    (void)mgr.onAlarmRaised(AnnunciationType::RESERVOIR_LOW, 0);
    (void)mgr.onAlarmSnoozed(AnnunciationType::RESERVOIR_LOW, 10);
    (void)mgr.onAlarmAcknowledged(AnnunciationType::RESERVOIR_LOW, 20);
    EXPECT_EQ(mgr.tick(1000).playTone, AudioTone::NONE);
    (void)mgr.onAlarmSnoozed(AnnunciationType::RESERVOIR_LOW, 1001);
    EXPECT_EQ(mgr.tick(2000).playTone, AudioTone::NONE);
}

TEST(AlarmAudioManagerTest, snooze_Should_NotStopAnotherAlarm)
{
    AlarmAudioManager mgr;
    (void)mgr.onAlarmRaised(AnnunciationType::OCCLUSION_DETECTED, 0);
    (void)mgr.onAlarmRaised(AnnunciationType::RESERVOIR_LOW, 0);
    EXPECT_FALSE(mgr.onAlarmSnoozed(AnnunciationType::RESERVOIR_LOW, 1).stopTone);
    EXPECT_EQ(mgr.tick(5).playTone, AudioTone::CRITICAL_ALARM);
}
