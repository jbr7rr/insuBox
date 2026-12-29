#ifndef ALARM_AUDIO_MANAGER_H
#define ALARM_AUDIO_MANAGER_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <pump/AnnunciationPolicy.h>
#include <pump/PumpServiceMessages.h>

/**
 * @brief Class C audible alarm tier.
 */
enum class AlarmAudioTier : uint8_t
{
    NONE = 0U,
    WARNING,
    CRITICAL
};

/**
 * @brief Buzzer actuation decision returned by `AlarmAudioManager`.
 */
struct AlarmAudioAction
{
    AudioTone playTone{AudioTone::NONE};
    bool stopTone{false};
};

/**
 * @brief Class C alarm cadence, bounded snooze, and HMI-chime preemption manager.
 *
 * @details Pure C++ policy class with no Zephyr RTOS dependencies. `PumpService` drives
 * `onAlarmRaised`, `onAlarmCleared`, `onAlarmAcknowledged`, `tick`, and `canPlayHmiChime`
 * under its service mutex and forwards the resulting `AlarmAudioAction` to `IPumpDevice`.
 */
class AlarmAudioManager
{
public:
    static constexpr size_t MAX_TRACKED_ALARMS = 8U;
    static constexpr int64_t CRITICAL_REPEAT_INTERVAL_SEC = 5;
    static constexpr int64_t WARNING_REPEAT_INTERVAL_SEC = 30;
    static constexpr int64_t CRITICAL_SNOOZE_SEC = annunciation_policy::SNOOZE_SEC;

    /**
     * @brief Classify a pump annunciation into its Class C audible alarm tier.
     *
     * @param type Pump annunciation type.
     * @return Audible tier (`CRITICAL`, `WARNING`, or `NONE`).
     */
    static AlarmAudioTier classify(AnnunciationType type);

    /**
     * @brief Check whether a tone is a non-critical HMI chime permitted from `HmiAudioRequest`.
     *
     * @param tone Candidate audio tone.
     * @return True if @p tone is a non-critical HMI chime, false for Class C alarm tones or `NONE`.
     */
    static bool isHmiChimeTone(AudioTone tone);

    /**
     * @brief Record a raised alarm and return any immediate buzzer action.
     *
     * @param type Annunciation type raised.
     * @param nowUptimeSec Current monotonic uptime in seconds.
     * @return Immediate buzzer action to execute.
     */
    AlarmAudioAction onAlarmRaised(AnnunciationType type, int64_t nowUptimeSec);

    /**
     * @brief Remove a cleared alarm and return any immediate buzzer action.
     *
     * @param type Annunciation type cleared.
     * @param nowUptimeSec Current monotonic uptime in seconds.
     * @return Immediate buzzer action to execute.
     */
    AlarmAudioAction onAlarmCleared(AnnunciationType type, int64_t nowUptimeSec);

    /**
     * @brief Acknowledge an active alarm (bounded snooze for CRITICAL, silence for WARNING).
     *
     * @param type Annunciation type acknowledged.
     * @param nowUptimeSec Current monotonic uptime in seconds.
     * @return Immediate buzzer action (e.g. `stopTone = true` when no other alarm is sounding).
     */
    AlarmAudioAction onAlarmAcknowledged(AnnunciationType type, int64_t nowUptimeSec);

    /**
     * @brief Silence an active alarm for `annunciation_policy::SNOOZE_SEC`, whatever its tier.
     *
     * @param type Annunciation type to snooze. Ignored if it is already silent.
     * @param nowUptimeSec Current monotonic uptime in seconds.
     * @return Immediate buzzer action (e.g. `stopTone = true` when no other alarm is sounding).
     */
    AlarmAudioAction onAlarmSnoozed(AnnunciationType type, int64_t nowUptimeSec);

    /**
     * @brief Advance alarm repeat cadence and bounded snooze timers.
     *
     * @param nowUptimeSec Current monotonic uptime in seconds.
     * @return Buzzer action if a repeat tone or snooze expiration is due.
     */
    AlarmAudioAction tick(int64_t nowUptimeSec);

    /**
     * @brief Determine whether a non-critical HMI chime is allowed or preempted by Class C alarms.
     *
     * @param tone Candidate audio tone requested by HMI.
     * @return True if @p tone is an HMI chime and no Class C alarm is currently sounding, false otherwise.
     */
    bool canPlayHmiChime(AudioTone tone) const;

    /**
     * @brief Check whether any CRITICAL alarm is currently sounding (active and not snoozed).
     *
     * @return True if at least one CRITICAL alarm is un-snoozed, false otherwise.
     */
    bool hasSoundingCriticalAlarm() const;

    /**
     * @brief Check whether any WARNING alarm is currently sounding (active and unacknowledged).
     *
     * @return True if at least one WARNING alarm is unacknowledged, false otherwise.
     */
    bool hasSoundingWarningAlarm() const;

    /**
     * @brief Check whether any CRITICAL alarm is tracked (sounding or snoozed).
     *
     * @return True if at least one CRITICAL alarm is active, false otherwise.
     */
    bool hasActiveCriticalAlarm() const;

    /**
     * @brief Check whether at least one tracked alarm is currently active.
     *
     * @return True if one or more alarms are tracked, false otherwise.
     */
    bool hasAnyTrackedAlarm() const
    {
        return mCount > 0U;
    }

    /**
     * @brief Check whether a specific annunciation is currently tracked by the audio manager.
     *
     * @param type Annunciation type to check.
     * @return True if @p type is currently tracked, false otherwise.
     */
    bool isTracking(AnnunciationType type) const
    {
        return findIndex(type) >= 0;
    }

    /**
     * @brief Return the number of currently tracked audible alarms.
     *
     * @return Count of tracked alarms (`0..MAX_TRACKED_ALARMS`).
     */
    size_t getTrackedAlarmCount() const
    {
        return mCount;
    }

private:
    struct TrackedAlarm
    {
        AnnunciationType type{AnnunciationType::SYSTEM_ISSUE};
        AlarmAudioTier tier{AlarmAudioTier::NONE};
        bool acknowledged{false};
        int64_t snoozeUntilUptimeSec{0};
    };

    int findIndex(AnnunciationType type) const;
    AlarmAudioAction stopIfSilent();

    std::array<TrackedAlarm, MAX_TRACKED_ALARMS> mAlarms{};
    size_t mCount{0U};
    AudioTone mLastPlayedTone{AudioTone::NONE};
    int64_t mLastPlayUptimeSec{-1};
};

#endif // ALARM_AUDIO_MANAGER_H
