#ifndef BASAL_SCHEDULER_H
#define BASAL_SCHEDULER_H

#include <ctime>
#include <pump/SafetyTypes.h>
#include <utils/LocalTime.h>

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
    static constexpr float MAX_BUSY_CARRYOVER_UNITS = 0.5f;

    /**
     * @brief Construct a BasalScheduler with quantization step and maximum tick delta bounds.
     *
     * @param minStepUnits Minimum micro-bolus quantum in Units.
     * @param maxTickDeltaSec Maximum elapsed seconds integrated in a single tick without flagging a clock jump.
     */
    explicit BasalScheduler(float minStepUnits = DEFAULT_MIN_STEP_UNITS,
                            int64_t maxTickDeltaSec = DEFAULT_MAX_TICK_DELTA_SEC);

    /**
     * @brief Validate and install a 24-hour basal profile.
     *
     * @param profile Basal profile containing sorted 24-hour segments starting at minute 0.
     * @param maxBasalRateUph Upper safety limit for segment rates in U/h.
     * @return True if the profile is valid and installed, false if validation fails.
     */
    bool setProfile(const BasalProfile &profile, float maxBasalRateUph = SafetyLimits::HARD_MAX_BASAL_RATE_UPH);

    /**
     * @brief Return the currently installed basal profile.
     *
     * @return Const reference to the stored `BasalProfile`.
     */
    const BasalProfile &getProfile() const
    {
        return mProfile;
    }

    /**
     * @brief Set the time zone of the 24-hour profile. Temporary rates keep their duration.
     *
     * @param zone Time zone of the pump.
     */
    void setTimeZone(const TimeZone &zone)
    {
        mZone = zone;
    }

    /**
     * @brief Count the time until @p now at the current rates. Call it before every change of the schedule.
     *
     * @param now Current UTC wall-clock timestamp in seconds.
     * @param maxBasalRateUph Upper safety clamp in U/h.
     * @param maxElapsedSec Optional monotonic uptime ceiling in seconds (negative = unbounded).
     * @return True if time was accrued up to @p now, false if the next `tick()` has to judge the clock.
     */
    bool accrue(time_t now, float maxBasalRateUph, int64_t maxElapsedSec);

    /**
     * @brief Change the time zone while running: the time until @p now still counts at the old zone's rate.
     *
     * @param zone New time zone of the pump.
     * @param now Current UTC wall-clock timestamp in seconds.
     * @param maxBasalRateUph Upper safety clamp in U/h.
     * @param maxElapsedSec Optional monotonic uptime ceiling in seconds (negative = unbounded).
     * @return True if time was accrued up to @p now, false if the next `tick()` has to judge the clock.
     */
    bool changeTimeZone(const TimeZone &zone, time_t now, float maxBasalRateUph, int64_t maxElapsedSec);

    /**
     * @brief Clamp stored profile segments and active TBR to a newly lowered max basal rate.
     *
     * @param maxBasalRateUph New maximum basal rate ceiling in U/h.
     * @return True if any segment or active TBR was clamped or cancelled, false otherwise.
     */
    bool enforceMaxBasalRate(float maxBasalRateUph);

    /**
     * @brief Start a temporary basal rate override.
     *
     * @param rateUph Temporary basal rate in U/h.
     * @param durationMinutes Duration of the temporary basal rate in minutes.
     * @param now Current UTC wall-clock timestamp in seconds.
     * @param maxBasalRateUph Upper safety limit for basal rate in U/h.
     * @return True if the TBR is valid and activated, false otherwise.
     */
    bool startTbr(float rateUph, uint16_t durationMinutes, time_t now,
                  float maxBasalRateUph = SafetyLimits::HARD_MAX_BASAL_RATE_UPH);

    /**
     * @brief Cancel any active temporary basal rate override immediately.
     */
    void cancelTbr();

    /**
     * @brief Check whether a temporary basal rate is currently active.
     *
     * @return True if a TBR is active, false otherwise.
     */
    bool isTbrActive() const
    {
        return mTbr.active;
    }

    /**
     * @brief Return the current temporary basal rate state.
     *
     * @return Const reference to the stored `TempBasalRate`.
     */
    const TempBasalRate &getTempBasalRate() const
    {
        return mTbr;
    }

    /**
     * @brief Reset tick anchor (e.g. after reboot, USB disconnect, or therapy pause) with zero catch-up.
     */
    void resetAnchor();

    /**
     * @brief Return whether the scheduler currently has a valid tick anchor timestamp.
     *
     * @return True if anchored, false before first tick or after `resetAnchor()`.
     */
    bool isAnchored() const
    {
        return mLastTickTimestamp > 0;
    }

    /**
     * @brief Return bounded undelivered basal units to the accumulator when delivery was deferred (e.g. PUMP_BUSY).
     *
     * @param units Undelivered basal insulin amount in Units to refund.
     * @param maxCarryoverUnits Upper bound on accumulated carryover in Units.
     */
    void refundUnits(float units, float maxCarryoverUnits = MAX_BUSY_CARRYOVER_UNITS);

    /**
     * @brief Clear and return all accumulated undelivered basal units (e.g. on safety rejection/lockout).
     *
     * @return Previously accumulated units (`>= 0.0f`), or `0.0f` if negative/empty.
     */
    float clearAccumulatedUnits();

    /**
     * @brief Clamp positive accumulated units to @p maxCarryoverUnits.
     *
     * @param maxCarryoverUnits Upper bound on accumulated carryover in Units.
     */
    void clampAccumulatedUnits(float maxCarryoverUnits);

    /**
     * @brief Feed a small motor step-quantization residual (`requested - delivered`) back into the accumulator.
     *
     * @details Compensates both under-delivery (`residualUnits > 0`) and over-delivery (`residualUnits < 0`)
     * so long-term basal delivery matches the scheduled rate without systematic rounding drift.
     *
     * @param residualUnits Difference `requestedUnits - deliveredUnits` in Units.
     * @param maxCarryoverUnits Upper bound on accumulated carryover in Units.
     */
    void applyQuantizationResidual(float residualUnits, float maxCarryoverUnits = MAX_BUSY_CARRYOVER_UNITS);

    /**
     * @brief Return the minimum deliverable basal micro-bolus step in Units.
     *
     * @return Minimum step size in Units.
     */
    float getMinStepUnits() const
    {
        return mMinStepUnits;
    }

    /**
     * @brief Look up the scheduled basal profile rate at a given UTC timestamp (read-only query).
     *
     * @param timestamp UTC Unix timestamp in seconds.
     * @return Scheduled basal rate in U/h, or 0.0f if @p timestamp is invalid or no profile is set.
     */
    float getScheduledRateAt(time_t timestamp) const;

    /**
     * @brief Look up the effective basal rate at a given UTC timestamp, accounting for an active TBR and safety cap.
     *
     * @param timestamp UTC Unix timestamp in seconds.
     * @param maxBasalRateUph Upper safety clamp in U/h.
     * @return Effective basal rate in U/h clamped to @p maxBasalRateUph, or 0.0f on invalid input.
     */
    float getEffectiveRateAt(time_t timestamp, float maxBasalRateUph = SafetyLimits::HARD_MAX_BASAL_RATE_UPH) const;

    /**
     * @brief Return the fractional basal units currently accumulated below one delivery quantum.
     *
     * @return Accumulated basal insulin in Units.
     */
    float getAccumulatedUnits() const
    {
        return mAccumulatedUnits;
    }

    /**
     * @brief Advance basal scheduler to @p now, clamping effective rate to @p maxBasalRateUph.
     * @param now Current UTC wall-clock timestamp in seconds.
     * @param maxBasalRateUph Upper safety clamp in U/h.
     * @param maxElapsedSec Optional monotonic uptime ceiling in seconds (negative = unbounded). Bounds accrued
     * delivery time even when wall clock drifts forward within tolerance.
     * @param maxSingleDeliveryUnits Optional upper bound on a single tick's payout in Units (`<= 0` = unbounded).
     * Excess accumulated units stay in the accumulator for subsequent ticks.
     * @return BasalTickResult with quantized units to deliver, TBR expiration flag, and clock-jump flag.
     */
    BasalTickResult tick(time_t now, float maxBasalRateUph = SafetyLimits::HARD_MAX_BASAL_RATE_UPH,
                         int64_t maxElapsedSec = -1, float maxSingleDeliveryUnits = 0.0f);

private:
    uint16_t minuteOfDayFromTimestamp(time_t timestamp) const;
    time_t nextBoundaryAfter(time_t timestamp) const;
    void accrueUntil(time_t now, float maxBasalRateUph, int64_t maxElapsedSec);

    BasalProfile mProfile{};
    TempBasalRate mTbr{};
    TimeZone mZone{};
    float mMinStepUnits{DEFAULT_MIN_STEP_UNITS};
    int64_t mMaxTickDeltaSec{DEFAULT_MAX_TICK_DELTA_SEC};
    time_t mLastTickTimestamp{0};
    float mAccumulatedUnits{0.0f};
    bool mTbrExpired{false}; ///< Expired since the last tick, not reported yet.
};

#endif // BASAL_SCHEDULER_H
