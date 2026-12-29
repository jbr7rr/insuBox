#include <pump/AlarmAudioManager.h>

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
    const AnnunciationSeverity severity = annunciation_policy::severity(type);
    if (severity == AnnunciationSeverity::INFO)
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
        mAlarms[mCount] = TrackedAlarm{type, severity, false, 0};
        ++mCount;
    }
    else if (severity == AnnunciationSeverity::CRITICAL)
    {
        // Evict a non-critical entry so a critical alarm is never dropped when the table is full
        for (size_t i = 0U; i < mCount; ++i)
        {
            if (mAlarms[i].severity != AnnunciationSeverity::CRITICAL)
            {
                mAlarms[i] = TrackedAlarm{type, severity, false, 0};
                break;
            }
        }
    }

    if (severity == AnnunciationSeverity::CRITICAL)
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
    entry.snoozeUntilUptimeSec =
        (entry.severity == AnnunciationSeverity::CRITICAL) ? nowUptimeSec + CRITICAL_SNOOZE_SEC : 0;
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
            snoozeExpired = snoozeExpired || entry.severity == AnnunciationSeverity::CRITICAL;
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
        if (mAlarms[i].severity == AnnunciationSeverity::CRITICAL && !mAlarms[i].acknowledged)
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
        if (mAlarms[i].severity == AnnunciationSeverity::WARNING && !mAlarms[i].acknowledged)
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
        if (mAlarms[i].severity == AnnunciationSeverity::CRITICAL)
        {
            return true;
        }
    }
    return false;
}

bool AlarmAudioManager::needsPeriodicTick() const
{
    for (size_t i = 0U; i < mCount; ++i)
    {
        if (!mAlarms[i].acknowledged || mAlarms[i].snoozeUntilUptimeSec > 0)
        {
            return true;
        }
    }
    return false;
}
