#include <pump/BasalScheduler.h>

#include <algorithm>
#include <cmath>
#include <utility>

#define LOG_LEVEL LOG_LEVEL_WRN
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_basal_scheduler);

namespace
{
    constexpr uint8_t MAX_SUBINTERVALS_PER_TICK = BasalProfile::MAX_SEGMENTS + 5U;
    constexpr float MIN_VALID_STEP_UNITS = 0.001f;
    constexpr float MAX_VALID_STEP_UNITS = 1.0f;
} // namespace

BasalScheduler::BasalScheduler(float minStepUnits, int64_t maxTickDeltaSec)
{
    mProfile.segmentCount = 1U;
    mProfile.segments[0] = BasalSegment{0U, 0.0f};

    if (std::isfinite(minStepUnits) && minStepUnits >= MIN_VALID_STEP_UNITS && minStepUnits <= MAX_VALID_STEP_UNITS)
    {
        mMinStepUnits = minStepUnits;
    }

    if (maxTickDeltaSec >= SafetyLimits::MIN_CLOCK_JUMP_SEC && maxTickDeltaSec <= SafetyLimits::MAX_CLOCK_JUMP_SEC)
    {
        mMaxTickDeltaSec = maxTickDeltaSec;
    }
}

bool BasalScheduler::setProfile(const BasalProfile &profile, float maxBasalRateUph)
{
    if (!profile.isValid(maxBasalRateUph))
    {
        LOG_ERR("Rejecting invalid basal profile");
        return false;
    }
    mProfile = profile;
    return true;
}

bool BasalScheduler::enforceMaxBasalRate(float maxBasalRateUph)
{
    if (!std::isfinite(maxBasalRateUph) || maxBasalRateUph <= 0.0f)
    {
        return false;
    }

    bool modified = false;
    for (uint8_t i = 0U; i < mProfile.segmentCount; ++i)
    {
        if (mProfile.segments[i].rateUph > maxBasalRateUph)
        {
            mProfile.segments[i].rateUph = maxBasalRateUph;
            modified = true;
        }
    }

    if (mTbr.active && mTbr.rateUph > maxBasalRateUph)
    {
        cancelTbr();
        modified = true;
    }

    return modified;
}

bool BasalScheduler::startTbr(float rateUph, uint16_t durationMinutes, time_t now, float maxBasalRateUph)
{
    if (!std::isfinite(rateUph) || rateUph < 0.0f || rateUph > maxBasalRateUph)
    {
        LOG_ERR("Invalid TBR rate");
        return false;
    }
    if (durationMinutes == 0U || durationMinutes > TempBasalRate::MAX_DURATION_MINUTES || now <= 0)
    {
        LOG_ERR("Invalid TBR duration or timestamp");
        return false;
    }

    mTbrExpired = false; // About the one that this replaces
    mTbr.active = true;
    mTbr.rateUph = rateUph;
    mTbr.startTimestamp = now;
    mTbr.endTimestamp = now + static_cast<time_t>(durationMinutes) * 60;
    return true;
}

void BasalScheduler::cancelTbr()
{
    mTbr.active = false;
    mTbr.rateUph = 0.0f;
    mTbr.startTimestamp = 0;
    mTbr.endTimestamp = 0;
}

void BasalScheduler::resetAnchor()
{
    mLastTickTimestamp = 0;
    mAccumulatedUnits = 0.0f;
}

void BasalScheduler::refundUnits(float units, float maxCarryoverUnits)
{
    if (!std::isfinite(units) || units <= 0.0f || !std::isfinite(maxCarryoverUnits) || maxCarryoverUnits <= 0.0f)
    {
        return;
    }
    mAccumulatedUnits = std::min(mAccumulatedUnits + units, maxCarryoverUnits);
}

float BasalScheduler::clearAccumulatedUnits()
{
    const float discarded = std::max(0.0f, mAccumulatedUnits);
    mAccumulatedUnits = 0.0f;
    return discarded;
}

void BasalScheduler::clampAccumulatedUnits(float maxCarryoverUnits)
{
    if (!std::isfinite(maxCarryoverUnits) || maxCarryoverUnits <= 0.0f)
    {
        return;
    }
    if (mAccumulatedUnits > maxCarryoverUnits)
    {
        mAccumulatedUnits = maxCarryoverUnits;
    }
}

void BasalScheduler::applyQuantizationResidual(float residualUnits, float maxCarryoverUnits)
{
    if (!std::isfinite(residualUnits) || !std::isfinite(maxCarryoverUnits) || maxCarryoverUnits <= 0.0f)
    {
        return;
    }
    if (std::fabs(residualUnits) > mMinStepUnits)
    {
        return;
    }
    mAccumulatedUnits = std::clamp(mAccumulatedUnits + residualUnits, -mMinStepUnits, maxCarryoverUnits);
}

uint16_t BasalScheduler::minuteOfDayFromTimestamp(time_t timestamp) const
{
    if (timestamp <= 0)
    {
        return 0U;
    }
    const int64_t localSec = static_cast<int64_t>(timestamp) + local_time::offsetSeconds(mZone, timestamp);
    const int64_t secOfDay = std::max<int64_t>(localSec, 0) % SECONDS_PER_DAY;
    return static_cast<uint16_t>(secOfDay / 60);
}

float BasalScheduler::getScheduledRateAt(time_t timestamp) const
{
    if (timestamp <= 0 || mProfile.segmentCount == 0U)
    {
        return 0.0f;
    }

    const uint16_t minuteOfDay = minuteOfDayFromTimestamp(timestamp);
    float rate = mProfile.segments[0].rateUph;
    for (uint8_t i = 0U; i < mProfile.segmentCount; ++i)
    {
        if (mProfile.segments[i].startMinuteOfDay <= minuteOfDay)
        {
            rate = mProfile.segments[i].rateUph;
        }
        else
        {
            break;
        }
    }
    return rate;
}

float BasalScheduler::getEffectiveRateAt(time_t timestamp, float maxBasalRateUph) const
{
    if (timestamp <= 0 || !std::isfinite(maxBasalRateUph) || maxBasalRateUph < 0.0f)
    {
        return 0.0f;
    }

    const float rawRate = (mTbr.active && timestamp >= mTbr.startTimestamp && timestamp < mTbr.endTimestamp)
                              ? mTbr.rateUph
                              : getScheduledRateAt(timestamp);
    return std::min(rawRate, maxBasalRateUph);
}

time_t BasalScheduler::nextBoundaryAfter(time_t timestamp) const
{
    const int64_t cursorSec = static_cast<int64_t>(timestamp);
    const int64_t localSec = std::max<int64_t>(cursorSec + local_time::offsetSeconds(mZone, timestamp), 0);
    const int64_t secOfDay = localSec % SECONDS_PER_DAY;
    const int64_t dayStart = cursorSec - secOfDay;     // Local midnight in UTC
    int64_t nextBoundary = dayStart + SECONDS_PER_DAY; // Midnight rollover boundary

    const int64_t offsetChange = static_cast<int64_t>(local_time::nextOffsetChange(mZone, timestamp));
    if (offsetChange > cursorSec)
    {
        nextBoundary = std::min(nextBoundary, offsetChange); // Daylight saving time starts or ends
    }

    for (uint8_t i = 0U; i < mProfile.segmentCount; ++i)
    {
        const int64_t segStartSec = static_cast<int64_t>(mProfile.segments[i].startMinuteOfDay) * 60;
        if (segStartSec > secOfDay)
        {
            nextBoundary = std::min(nextBoundary, dayStart + segStartSec);
            break;
        }
    }

    if (mTbr.active)
    {
        const int64_t tbrStartSec = static_cast<int64_t>(mTbr.startTimestamp);
        const int64_t tbrEndSec = static_cast<int64_t>(mTbr.endTimestamp);
        if (tbrStartSec > cursorSec)
        {
            nextBoundary = std::min(nextBoundary, tbrStartSec);
        }
        if (tbrEndSec > cursorSec)
        {
            nextBoundary = std::min(nextBoundary, tbrEndSec);
        }
    }

    return static_cast<time_t>(nextBoundary);
}

void BasalScheduler::accrueUntil(time_t now, float maxBasalRateUph, int64_t maxElapsedSec)
{
    const int64_t dt = static_cast<int64_t>(now) - static_cast<int64_t>(mLastTickTimestamp);
    const int64_t integrationSec = (maxElapsedSec >= 0 && dt > maxElapsedSec) ? maxElapsedSec : dt;
    const time_t integrationEnd = static_cast<time_t>(static_cast<int64_t>(mLastTickTimestamp) + integrationSec);

    time_t cursor = mLastTickTimestamp;
    for (uint8_t iter = 0U; iter < MAX_SUBINTERVALS_PER_TICK && cursor < integrationEnd; ++iter)
    {
        const time_t boundary = nextBoundaryAfter(cursor);
        const time_t subEnd = (boundary < integrationEnd) ? boundary : integrationEnd;
        const int64_t subDt = static_cast<int64_t>(subEnd) - static_cast<int64_t>(cursor);

        const float rateUph = getEffectiveRateAt(cursor, maxBasalRateUph);
        if (rateUph > 0.0f && subDt > 0)
        {
            mAccumulatedUnits += rateUph * (static_cast<float>(subDt) / static_cast<float>(SECONDS_PER_HOUR));
        }

        cursor = subEnd;
        if (mTbr.active && cursor >= mTbr.endTimestamp)
        {
            cancelTbr();
            mTbrExpired = true;
        }
    }

    if (mTbr.active && now >= mTbr.endTimestamp)
    {
        cancelTbr();
        mTbrExpired = true;
    }
    mLastTickTimestamp = now;
}

bool BasalScheduler::accrue(time_t now, float maxBasalRateUph, int64_t maxElapsedSec)
{
    const int64_t dt = static_cast<int64_t>(now) - static_cast<int64_t>(mLastTickTimestamp);
    const bool canAccrue =
        isAnchored() && dt >= 0 && dt <= mMaxTickDeltaSec && std::isfinite(maxBasalRateUph) && maxBasalRateUph >= 0.0f;
    if (canAccrue)
    {
        accrueUntil(now, maxBasalRateUph, maxElapsedSec);
    }
    return canAccrue;
}

bool BasalScheduler::changeTimeZone(const TimeZone &zone, time_t now, float maxBasalRateUph, int64_t maxElapsedSec)
{
    const bool accrued = accrue(now, maxBasalRateUph, maxElapsedSec);
    mZone = zone;
    return accrued;
}

BasalTickResult BasalScheduler::tick(time_t now, float maxBasalRateUph, int64_t maxElapsedSec,
                                     float maxSingleDeliveryUnits)
{
    BasalTickResult result{};
    if (now <= 0 || !std::isfinite(maxBasalRateUph) || maxBasalRateUph < 0.0f)
    {
        LOG_ERR("Invalid arguments passed to BasalScheduler::tick");
        return result;
    }

    // First tick after init/reboot: anchor only, zero catch-up
    if (mLastTickTimestamp <= 0)
    {
        mLastTickTimestamp = now;
        if (mTbr.active && now >= mTbr.endTimestamp)
        {
            cancelTbr();
            result.tbrExpired = true;
        }
        return result;
    }

    const int64_t dt = static_cast<int64_t>(now) - static_cast<int64_t>(mLastTickTimestamp);
    // Backward jump or excessive forward jump: re-anchor with zero silent catch-up
    if (dt < 0 || dt > mMaxTickDeltaSec)
    {
        LOG_WRN("BasalScheduler clock jump (dt=%lld s); re-anchoring with zero catch-up", static_cast<long long>(dt));
        mLastTickTimestamp = now;
        mAccumulatedUnits = 0.0f;
        result.clockJumpDetected = true;
        if (mTbr.active)
        {
            cancelTbr();
            result.tbrExpired = true;
        }
        return result;
    }

    // Adds nothing when a change of the schedule already counted this second, but its steps still have to be paid out
    accrueUntil(now, maxBasalRateUph, maxElapsedSec);
    result.tbrExpired = std::exchange(mTbrExpired, false);

    if ((mAccumulatedUnits + 1e-6f) >= mMinStepUnits)
    {
        float steps = std::floor((mAccumulatedUnits + 1e-6f) / mMinStepUnits);
        if (std::isfinite(maxSingleDeliveryUnits) && maxSingleDeliveryUnits > 0.0f)
        {
            const float maxSteps = std::floor((maxSingleDeliveryUnits + 1e-6f) / mMinStepUnits);
            steps = std::min(steps, maxSteps);
        }
        if (steps > 0.0f)
        {
            const float deliver = steps * mMinStepUnits;
            mAccumulatedUnits = std::max(0.0f, mAccumulatedUnits - deliver);
            result.unitsToDeliver = deliver;
        }
    }

    return result;
}
