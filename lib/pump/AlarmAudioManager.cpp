#include <pump/AlarmAudioManager.h>

AlarmAudioTier AlarmAudioManager::classify(AnnunciationType type)
{
    switch (type)
    {
    case AnnunciationType::OCCLUSION_DETECTED:
    case AnnunciationType::MECHANICAL_ISSUE:
    case AnnunciationType::SYSTEM_ISSUE:
    case AnnunciationType::RESERVOIR_EMPTY:
    case AnnunciationType::BATTERY_EMPTY:
    case AnnunciationType::RESERVOIR_ISSUE:
    case AnnunciationType::INFUSION_SET_DETACHED:
        return AlarmAudioTier::CRITICAL;

    case AnnunciationType::INFUSION_SET_INCOMPLETE:
    case AnnunciationType::PRIMING_ISSUE:
    case AnnunciationType::DATE_TIME_ISSUE:
    case AnnunciationType::MAX_DELIVERY:
    case AnnunciationType::RESERVOIR_LOW:
    case AnnunciationType::BATTERY_LOW:
    case AnnunciationType::POWER_SOURCE_INSUFFICIENT:
    case AnnunciationType::TEMPERATURE_OUT_OF_RANGE:
    case AnnunciationType::TEMPERATURE:
    case AnnunciationType::AIR_PRESSURE_OUT_OF_RANGE:
        return AlarmAudioTier::WARNING;

    case AnnunciationType::BOLUS_CANCELED:
    case AnnunciationType::TBR_CANCELED:
    case AnnunciationType::TBR_OVER:
    case AnnunciationType::BATTERY_MEDIUM:
    case AnnunciationType::BATTERY_FULL:
    default:
        return AlarmAudioTier::NONE;
    }
}

bool AlarmAudioManager::isHmiChimeTone(AudioTone tone)
{
    return (tone == AudioTone::HMI_WELCOME || tone == AudioTone::HMI_KEY_CLICK || tone == AudioTone::HMI_CONFIRM ||
            tone == AudioTone::HMI_SUCCESS);
}

int AlarmAudioManager::findIndex(AnnunciationType type) const
{
    for (size_t i = 0U; i < mCount; ++i)
    {
        if (mAlarms[i].type == type)
        {
            return static_cast<int>(i);
        }
    }
    return -1;
}

AlarmAudioAction AlarmAudioManager::onAlarmRaised(AnnunciationType type, int64_t nowUptimeSec)
{
    AlarmAudioAction action{};
    const AlarmAudioTier tier = classify(type);
    if (tier == AlarmAudioTier::NONE)
    {
        return action;
    }

    const int existingIdx = findIndex(type);
    if (existingIdx >= 0)
    {
        // Preserve acknowledgement/snooze state for an already-active alarm (e.g., repeated
        // rejections on basal ticks during an ongoing lockout); only a cleared-and-re-raised
        // alarm restarts immediate audio.
        return action;
    }
    if (mCount < MAX_TRACKED_ALARMS)
    {
        mAlarms[mCount] = TrackedAlarm{type, tier, false, 0};
        ++mCount;
    }
    else if (tier == AlarmAudioTier::CRITICAL)
    {
        // Evict a non-critical entry so a critical alarm is never dropped when the table is full
        for (size_t i = 0U; i < mCount; ++i)
        {
            if (mAlarms[i].tier != AlarmAudioTier::CRITICAL)
            {
                mAlarms[i] = TrackedAlarm{type, tier, false, 0};
                break;
            }
        }
    }

    if (tier == AlarmAudioTier::CRITICAL)
    {
        action.playTone = AudioTone::CRITICAL_ALARM;
        mLastPlayedTone = AudioTone::CRITICAL_ALARM;
        mLastPlayUptimeSec = nowUptimeSec;
    }
    else if (!hasSoundingCriticalAlarm())
    {
        action.playTone = AudioTone::WARNING_ALARM;
        mLastPlayedTone = AudioTone::WARNING_ALARM;
        mLastPlayUptimeSec = nowUptimeSec;
    }

    return action;
}

AlarmAudioAction AlarmAudioManager::onAlarmCleared(AnnunciationType type, int64_t nowUptimeSec)
{
    AlarmAudioAction action{};
    const int idx = findIndex(type);
    if (idx < 0)
    {
        return action;
    }

    const size_t removeIdx = static_cast<size_t>(idx);
    for (size_t i = removeIdx; i + 1U < mCount; ++i)
    {
        mAlarms[i] = mAlarms[i + 1U];
    }
    --mCount;
    mAlarms[mCount] = TrackedAlarm{};

    if (!hasSoundingCriticalAlarm() && !hasSoundingWarningAlarm())
    {
        if (mLastPlayedTone != AudioTone::NONE)
        {
            action.stopTone = true;
            mLastPlayedTone = AudioTone::NONE;
            mLastPlayUptimeSec = -1;
        }
    }
    else if (mLastPlayedTone == AudioTone::CRITICAL_ALARM && !hasSoundingCriticalAlarm() && hasSoundingWarningAlarm())
    {
        action.playTone = AudioTone::WARNING_ALARM;
        mLastPlayedTone = AudioTone::WARNING_ALARM;
        mLastPlayUptimeSec = nowUptimeSec;
    }

    return action;
}

AlarmAudioAction AlarmAudioManager::onAlarmAcknowledged(AnnunciationType type, int64_t nowUptimeSec)
{
    AlarmAudioAction action{};
    const int idx = findIndex(type);
    if (idx < 0)
    {
        return action;
    }

    TrackedAlarm &entry = mAlarms[static_cast<size_t>(idx)];
    entry.acknowledged = true;
    entry.snoozeUntilUptimeSec = (entry.tier == AlarmAudioTier::CRITICAL) ? nowUptimeSec + CRITICAL_SNOOZE_SEC : 0;
    return stopIfSilent();
}

AlarmAudioAction AlarmAudioManager::onAlarmSnoozed(AnnunciationType type, int64_t nowUptimeSec)
{
    const int idx = findIndex(type);
    if (idx < 0 || mAlarms[static_cast<size_t>(idx)].acknowledged)
    {
        return {};
    }
    TrackedAlarm &entry = mAlarms[static_cast<size_t>(idx)];
    entry.acknowledged = true;
    entry.snoozeUntilUptimeSec = nowUptimeSec + annunciation_policy::SNOOZE_SEC;
    return stopIfSilent();
}

AlarmAudioAction AlarmAudioManager::stopIfSilent()
{
    AlarmAudioAction action{};
    if (!hasSoundingCriticalAlarm() && !hasSoundingWarningAlarm())
    {
        action.stopTone = true;
        mLastPlayedTone = AudioTone::NONE;
        mLastPlayUptimeSec = -1;
    }
    return action;
}

AlarmAudioAction AlarmAudioManager::tick(int64_t nowUptimeSec)
{
    AlarmAudioAction action{};

    bool snoozeExpired = false;
    for (size_t i = 0U; i < mCount; ++i)
    {
        TrackedAlarm &entry = mAlarms[i];
        if (entry.acknowledged && entry.snoozeUntilUptimeSec > 0 && nowUptimeSec >= entry.snoozeUntilUptimeSec)
        {
            entry.acknowledged = false;
            entry.snoozeUntilUptimeSec = 0;
            snoozeExpired = snoozeExpired || entry.tier == AlarmAudioTier::CRITICAL;
        }
    }

    if (hasSoundingCriticalAlarm())
    {
        if (snoozeExpired || mLastPlayedTone != AudioTone::CRITICAL_ALARM || mLastPlayUptimeSec < 0 ||
            (nowUptimeSec - mLastPlayUptimeSec) >= CRITICAL_REPEAT_INTERVAL_SEC)
        {
            action.playTone = AudioTone::CRITICAL_ALARM;
            mLastPlayedTone = AudioTone::CRITICAL_ALARM;
            mLastPlayUptimeSec = nowUptimeSec;
        }
        return action;
    }

    if (hasSoundingWarningAlarm())
    {
        if (mLastPlayedTone != AudioTone::WARNING_ALARM || mLastPlayUptimeSec < 0 ||
            (nowUptimeSec - mLastPlayUptimeSec) >= WARNING_REPEAT_INTERVAL_SEC)
        {
            action.playTone = AudioTone::WARNING_ALARM;
            mLastPlayedTone = AudioTone::WARNING_ALARM;
            mLastPlayUptimeSec = nowUptimeSec;
        }
        return action;
    }

    return action;
}

bool AlarmAudioManager::canPlayHmiChime(AudioTone tone) const
{
    if (!isHmiChimeTone(tone))
    {
        return false;
    }
    return !hasSoundingCriticalAlarm() && !hasSoundingWarningAlarm();
}

bool AlarmAudioManager::hasSoundingCriticalAlarm() const
{
    for (size_t i = 0U; i < mCount; ++i)
    {
        if (mAlarms[i].tier == AlarmAudioTier::CRITICAL && !mAlarms[i].acknowledged)
        {
            return true;
        }
    }
    return false;
}

bool AlarmAudioManager::hasSoundingWarningAlarm() const
{
    for (size_t i = 0U; i < mCount; ++i)
    {
        if (mAlarms[i].tier == AlarmAudioTier::WARNING && !mAlarms[i].acknowledged)
        {
            return true;
        }
    }
    return false;
}

bool AlarmAudioManager::hasActiveCriticalAlarm() const
{
    for (size_t i = 0U; i < mCount; ++i)
    {
        if (mAlarms[i].tier == AlarmAudioTier::CRITICAL)
        {
            return true;
        }
    }
    return false;
}
