#ifndef BASAL_SCHEDULER_H
#define BASAL_SCHEDULER_H

#include <ctime>
#include <pump/SafetyTypes.h>

struct BasalTickResult
{
    float unitsToDeliver{0.0f};
    bool tbrExpired{false};
    bool clockJumpDetected{false};
};

class BasalScheduler
{
public:
    static constexpr float DEFAULT_MIN_STEP_UNITS = 0.05f;
    static constexpr int64_t DEFAULT_MAX_TICK_DELTA_SEC = 600;
    static constexpr int64_t SECONDS_PER_DAY = 86400;
    static constexpr int64_t SECONDS_PER_HOUR = 3600;

    explicit BasalScheduler(float minStepUnits = DEFAULT_MIN_STEP_UNITS,
                            int64_t maxTickDeltaSec = DEFAULT_MAX_TICK_DELTA_SEC);

    bool setProfile(const BasalProfile &profile, float maxBasalRateUph = SafetyLimits::HARD_MAX_BASAL_RATE_UPH);
    const BasalProfile &getProfile() const
    {
        return mProfile;
    }

    bool startAbsoluteTbr(float rateUph, uint16_t durationMinutes, time_t now,
                          float maxBasalRateUph = SafetyLimits::HARD_MAX_BASAL_RATE_UPH);
    bool startPercentageTbr(uint16_t percentage, uint16_t durationMinutes, time_t now,
                            float maxBasalRateUph = SafetyLimits::HARD_MAX_BASAL_RATE_UPH);
    void cancelTbr();
    const TempBasalRate &getTempBasalRate() const
    {
        return mTbr;
    }

    /**
     * @brief Reset tick anchor (e.g. after reboot or therapy pause) without delivering catch-up insulin.
     */
    void resetAnchor();

    float getScheduledRateAt(time_t timestamp) const;
    float getEffectiveRateAt(time_t timestamp) const;
    float getAccumulatedUnits() const
    {
        return mAccumulatedUnits;
    }

    /**
     * @brief Advance basal scheduler to `now`.
     *
     * Guarantees zero silent catch-up boluses after reboot, pause, or clock jump.
     */
    BasalTickResult tick(time_t now);

private:
    static uint16_t minuteOfDayFromTimestamp(time_t timestamp);
    time_t nextBoundaryAfter(time_t t) const;

    BasalProfile mProfile{};
    TempBasalRate mTbr{};
    float mMinStepUnits{DEFAULT_MIN_STEP_UNITS};
    int64_t mMaxTickDeltaSec{DEFAULT_MAX_TICK_DELTA_SEC};
    time_t mLastTickTimestamp{0};
    float mAccumulatedUnits{0.0f};
};

#endif // BASAL_SCHEDULER_H
