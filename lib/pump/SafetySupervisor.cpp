#include <pump/SafetySupervisor.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace
{
    SafetyDecision allow()
    {
        return SafetyDecision{true, SafetyRejectReason::NONE, std::nullopt};
    }

    SafetyDecision reject(SafetyRejectReason reason, std::optional<AnnunciationType> annunciation = std::nullopt)
    {
        return SafetyDecision{false, reason, annunciation};
    }
} // namespace

SafetySupervisor::SafetySupervisor(const IClock &clock, const DeliveryLedger &ledger)
    : mClock(clock), mLedger(ledger), mLimits(ledger.getSafetyLimits())
{
}

bool SafetySupervisor::setLimits(const SafetyLimits &limits)
{
    if (!limits.isValid())
    {
        return false;
    }
    mLimits = limits;
    return true;
}

void SafetySupervisor::setActiveMode(PumpActiveMode mode)
{
    if (mode != PumpActiveMode::IDLE && mode != PumpActiveMode::FAULT_LOCKOUT)
    {
        mRetracted = false; // Any motion leaves the bottom stop; the device confirms the next retract.
    }
    const bool nonEmptyFault = (mFaultLockoutMask & ~FaultLockoutFlags::RESERVOIR_EMPTY) != 0U;
    if (nonEmptyFault && mode != PumpActiveMode::FAULT_LOCKOUT)
    {
        return;
    }
    if (mFaultLockoutMask == FaultLockoutFlags::RESERVOIR_EMPTY && mode == PumpActiveMode::IDLE)
    {
        mActiveMode = PumpActiveMode::FAULT_LOCKOUT;
        return;
    }
    mActiveMode = mode;
}

void SafetySupervisor::setReservoirState(bool attached, bool levelKnown, float levelUnits)
{
    mReservoirAttached = attached;
    if (!attached)
    {
        mPrimed = false;
    }

    if (levelKnown && std::isfinite(levelUnits) && levelUnits >= 0.0f)
    {
        mReservoirLevelKnown = true;
        mReservoirLevelUnits = levelUnits;
    }
    else
    {
        mReservoirLevelKnown = false;
        mReservoirLevelUnits = 0.0f;
    }
}

void SafetySupervisor::setPrimed(bool primed)
{
    if (primed && !mReservoirAttached)
    {
        mPrimed = false;
        return;
    }
    mPrimed = primed;
}

void SafetySupervisor::setCalibrated(bool calibrated)
{
    mCalibrated = calibrated;
}

void SafetySupervisor::setUsbConnected(bool connected)
{
    mUsbConnected = connected;
}

void SafetySupervisor::setMagneticInterference(bool active)
{
    mMagneticInterference = active;
}

void SafetySupervisor::latchFault(uint8_t faultFlags)
{
    if (faultFlags == FaultLockoutFlags::NONE)
    {
        return;
    }
    mFaultLockoutMask |= faultFlags;
    mActiveMode = PumpActiveMode::FAULT_LOCKOUT;
}

void SafetySupervisor::clearFault(uint8_t faultFlags)
{
    mFaultLockoutMask = static_cast<uint8_t>(mFaultLockoutMask & ~faultFlags);
    if (mFaultLockoutMask == FaultLockoutFlags::NONE && mActiveMode == PumpActiveMode::FAULT_LOCKOUT)
    {
        mActiveMode = PumpActiveMode::IDLE;
    }
}

bool SafetySupervisor::isReservoirLow() const
{
    if (!mReservoirAttached || !mReservoirLevelKnown || mLimits.lowReservoirWarningUnits <= 0.0f)
    {
        return false;
    }
    return mReservoirLevelUnits > VOLUME_EPSILON_U &&
           mReservoirLevelUnits <= (mLimits.lowReservoirWarningUnits + VOLUME_EPSILON_U);
}

bool SafetySupervisor::isReservoirEmpty() const
{
    return mReservoirAttached && mReservoirLevelKnown && (mReservoirLevelUnits <= VOLUME_EPSILON_U);
}

AnnunciationType SafetySupervisor::primaryFaultAnnunciation() const
{
    if (hasFault(FaultLockoutFlags::OCCLUSION))
    {
        return AnnunciationType::OCCLUSION_DETECTED;
    }
    if (hasFault(FaultLockoutFlags::MAGNETIC))
    {
        return AnnunciationType::MAGNETIC_FAULT;
    }
    if (hasFault(FaultLockoutFlags::HARDWARE))
    {
        return AnnunciationType::MECHANICAL_ISSUE;
    }
    if (hasFault(FaultLockoutFlags::STORAGE))
    {
        return AnnunciationType::SYSTEM_ISSUE;
    }
    if (hasFault(FaultLockoutFlags::RESERVOIR_EMPTY))
    {
        return AnnunciationType::RESERVOIR_EMPTY;
    }
    return AnnunciationType::SYSTEM_ISSUE;
}

void SafetySupervisor::seedMinValidTimestamp(time_t minTimestamp)
{
    if (minTimestamp > mMinValidTimestamp)
    {
        mMinValidTimestamp = minTimestamp;
    }
}

ClockSyncResult SafetySupervisor::syncClock(time_t now)
{
    ClockSyncResult result{};
    if (now <= 0)
    {
        return result;
    }

    const int64_t uptimeSec = mClock.uptimeSeconds();
    if (mLastSeenTimestamp > 0)
    {
        const int64_t wallDelta = static_cast<int64_t>(now) - static_cast<int64_t>(mLastSeenTimestamp);
        const int64_t uptimeDelta = uptimeSec - mLastSeenUptimeSec;
        const int64_t shiftDelta = wallDelta - uptimeDelta;
        const int64_t absDrift = std::llabs(shiftDelta);

        if (wallDelta < -BACKWARD_SYNC_TOLERANCE_SEC || absDrift > mLimits.maxClockJumpSec)
        {
            mClockJumpLatched = true;
            result.jumpLatched = true;
        }
        if (absDrift > BACKWARD_SYNC_TOLERANCE_SEC)
        {
            result.shiftDeltaSec = shiftDelta;
        }

        mLastSeenTimestamp = now;
        mLastSeenUptimeSec = uptimeSec;
        mMinValidTimestamp = (shiftDelta < -BACKWARD_SYNC_TOLERANCE_SEC) ? now : std::max(mMinValidTimestamp, now);
        return result;
    }

    if (now < MIN_PLAUSIBLE_EPOCH || (mMinValidTimestamp > 0 && now < mMinValidTimestamp))
    {
        // Unsynced RTC (e.g. 1970 epoch on fresh boot or post-reboot): do not latch or poison mLastSeenTimestamp
        return result;
    }

    mLastSeenTimestamp = now;
    mLastSeenUptimeSec = uptimeSec;
    mMinValidTimestamp = std::max(mMinValidTimestamp, now);
    return result;
}

bool SafetySupervisor::acknowledgeClockJump(time_t newReferenceTimestamp)
{
    if (newReferenceTimestamp <= 0)
    {
        return false;
    }
    mClockJumpLatched = false;
    mLastSeenTimestamp = newReferenceTimestamp;
    mLastSeenUptimeSec = mClock.uptimeSeconds();
    // Explicit user acknowledgment may lower the minimum valid timestamp (e.g., backward clock correction)
    mMinValidTimestamp = newReferenceTimestamp;
    return true;
}

bool SafetySupervisor::isClockReady(time_t now) const
{
    return isTimeValid(now) && mTimeZoneKnown;
}

bool SafetySupervisor::isTimeValid(time_t now) const
{
    if (now <= 0 || mClockJumpLatched)
    {
        return false;
    }
    return mLastSeenTimestamp > 0 ||
           (now >= MIN_PLAUSIBLE_EPOCH && (mMinValidTimestamp <= 0 || now >= mMinValidTimestamp));
}

SafetyDecision SafetySupervisor::checkClockAndTimestamp(time_t now)
{
    if (now <= 0)
    {
        return reject(SafetyRejectReason::INVALID_INPUT, AnnunciationType::DATE_TIME_ISSUE);
    }

    (void)syncClock(now);

    if (mClockJumpLatched)
    {
        return reject(SafetyRejectReason::CLOCK_JUMP, AnnunciationType::DATE_TIME_ISSUE);
    }

    if (!isTimeValid(now))
    {
        // Unsynced clock (e.g. 1970 epoch on fresh boot or post-reboot): reject without latching so CTS sync unblocks
        return reject(SafetyRejectReason::CLOCK_JUMP, AnnunciationType::DATE_TIME_ISSUE);
    }

    if (!mTimeZoneKnown)
    {
        // The basal schedule would run hours off, so the user has to choose a time zone first
        return reject(SafetyRejectReason::TIME_ZONE_NOT_SET, AnnunciationType::DATE_TIME_ISSUE);
    }

    return allow();
}

SafetyDecision SafetySupervisor::checkCommonDeliveryPreconditions(float amountUnits, time_t now)
{
    if (!std::isfinite(amountUnits) || amountUnits <= 0.0f)
    {
        return reject(SafetyRejectReason::INVALID_INPUT);
    }

    const SafetyDecision clockDecision = checkClockAndTimestamp(now);
    if (!clockDecision.allowed)
    {
        return clockDecision;
    }

    const SafetyDecision lockoutDecision = checkLockouts();
    if (!lockoutDecision.allowed)
    {
        return lockoutDecision;
    }

    if (mActiveMode != PumpActiveMode::IDLE)
    {
        return reject(SafetyRejectReason::PUMP_BUSY);
    }

    const SafetyDecision reservoirDecision = checkReservoirReady();
    if (!reservoirDecision.allowed)
    {
        return reservoirDecision;
    }

    if (amountUnits > mReservoirLevelUnits + VOLUME_EPSILON_U)
    {
        return reject(SafetyRejectReason::INSUFFICIENT_RESERVOIR, AnnunciationType::RESERVOIR_LOW);
    }

    return allow();
}

SafetyDecision SafetySupervisor::checkLockouts(bool ignoreTherapyStop) const
{
    if (isFaulted())
    {
        return reject(SafetyRejectReason::FAULT_LOCKOUT, primaryFaultAnnunciation());
    }

    if (mTherapyStopped && !ignoreTherapyStop)
    {
        return reject(SafetyRejectReason::THERAPY_STOPPED);
    }

    if (mUsbConnected)
    {
        return reject(SafetyRejectReason::USB_WEAR_INTERLOCK, AnnunciationType::SYSTEM_ISSUE);
    }

    if (mMagneticInterference)
    {
        return reject(SafetyRejectReason::MAGNETIC_INTERFERENCE, AnnunciationType::MAGNETIC_INTERFERENCE);
    }

    if (!mCalibrated)
    {
        return reject(SafetyRejectReason::NOT_CALIBRATED, AnnunciationType::SYSTEM_ISSUE);
    }

    return allow();
}

SafetyDecision SafetySupervisor::checkReservoirReady() const
{
    if (!mReservoirAttached)
    {
        return reject(SafetyRejectReason::RESERVOIR_DETACHED, AnnunciationType::RESERVOIR_ISSUE);
    }

    if (!mPrimed)
    {
        return reject(SafetyRejectReason::NOT_PRIMED, AnnunciationType::PRIMING_ISSUE);
    }

    if (!mReservoirLevelKnown || mReservoirLevelUnits <= VOLUME_EPSILON_U)
    {
        return reject(SafetyRejectReason::INSUFFICIENT_RESERVOIR, AnnunciationType::RESERVOIR_EMPTY);
    }

    return allow();
}

bool SafetySupervisor::isDeliveryReady(time_t now) const
{
    return isClockReady(now) && checkLockouts().allowed && checkReservoirReady().allowed;
}

SafetyDecision SafetySupervisor::checkCumulativeDeliveryCaps(float amountUnits, time_t now) const
{
    const float hourlyDelivered = mLedger.getDeliveredWithinWindow(now, ONE_HOUR_SECONDS);
    if ((hourlyDelivered + amountUnits) > (mLimits.maxHourlyDeliveryUnits + VOLUME_EPSILON_U))
    {
        return reject(SafetyRejectReason::EXCEEDS_MAX_HOURLY_DELIVERY, AnnunciationType::MAX_DELIVERY);
    }

    return allow();
}

SafetyDecision SafetySupervisor::evaluateBolus(float amountUnits, time_t requestTimestamp)
{
    const time_t now = mClock.now();
    if (requestTimestamp < 0)
    {
        return reject(SafetyRejectReason::INVALID_INPUT);
    }

    const SafetyDecision pre = checkCommonDeliveryPreconditions(amountUnits, now);
    if (!pre.allowed)
    {
        return pre;
    }

    if (amountUnits < (SafetyLimits::MIN_BOLUS_UNITS - VOLUME_EPSILON_U))
    {
        return reject(SafetyRejectReason::BELOW_MIN_BOLUS);
    }

    if (amountUnits > (mLimits.maxSingleBolusUnits + VOLUME_EPSILON_U))
    {
        return reject(SafetyRejectReason::EXCEEDS_MAX_SINGLE_BOLUS, AnnunciationType::MAX_DELIVERY);
    }

    return checkCumulativeDeliveryCaps(amountUnits, now);
}

SafetyDecision SafetySupervisor::evaluateBasalMicroBolus(float amountUnits, time_t now)
{
    const SafetyDecision pre = checkCommonDeliveryPreconditions(amountUnits, now);
    if (!pre.allowed)
    {
        return pre;
    }

    if (amountUnits > (mLimits.maxSingleBolusUnits + VOLUME_EPSILON_U))
    {
        return reject(SafetyRejectReason::EXCEEDS_MAX_SINGLE_BOLUS, AnnunciationType::MAX_DELIVERY);
    }

    return checkCumulativeDeliveryCaps(amountUnits, now);
}

SafetyDecision SafetySupervisor::evaluateTempBasal(float rateUph, uint16_t durationMinutes, time_t now)
{
    if (!std::isfinite(rateUph) || rateUph < 0.0f || durationMinutes == 0U ||
        durationMinutes > TempBasalRate::MAX_DURATION_MINUTES)
    {
        return reject(SafetyRejectReason::INVALID_INPUT);
    }

    const SafetyDecision clockDecision = checkClockAndTimestamp(now);
    if (!clockDecision.allowed)
    {
        return clockDecision;
    }

    if (isFaulted())
    {
        return reject(SafetyRejectReason::FAULT_LOCKOUT, primaryFaultAnnunciation());
    }

    if (mTherapyStopped)
    {
        return reject(SafetyRejectReason::THERAPY_STOPPED);
    }

    if (mUsbConnected)
    {
        return reject(SafetyRejectReason::USB_WEAR_INTERLOCK, AnnunciationType::SYSTEM_ISSUE);
    }

    if (mMagneticInterference)
    {
        return reject(SafetyRejectReason::MAGNETIC_INTERFERENCE, AnnunciationType::MAGNETIC_INTERFERENCE);
    }

    if (!mCalibrated)
    {
        return reject(SafetyRejectReason::NOT_CALIBRATED, AnnunciationType::SYSTEM_ISSUE);
    }

    if (!mReservoirAttached)
    {
        return reject(SafetyRejectReason::RESERVOIR_DETACHED, AnnunciationType::RESERVOIR_ISSUE);
    }

    if (!mPrimed)
    {
        return reject(SafetyRejectReason::NOT_PRIMED, AnnunciationType::PRIMING_ISSUE);
    }

    if (rateUph > (mLimits.maxBasalRateUph + VOLUME_EPSILON_U))
    {
        return reject(SafetyRejectReason::EXCEEDS_MAX_BASAL_RATE, AnnunciationType::MAX_DELIVERY);
    }

    return allow();
}

SafetyDecision SafetySupervisor::evaluateBasalProfile(const BasalProfile &profile) const
{
    if (profile.segmentCount == 0U || profile.segmentCount > BasalProfile::MAX_SEGMENTS)
    {
        return reject(SafetyRejectReason::INVALID_INPUT);
    }

    if (!profile.isValid(SafetyLimits::HARD_MAX_BASAL_RATE_UPH))
    {
        return reject(SafetyRejectReason::INVALID_INPUT);
    }

    if (!profile.isValid(mLimits.maxBasalRateUph))
    {
        return reject(SafetyRejectReason::EXCEEDS_MAX_BASAL_RATE, AnnunciationType::MAX_DELIVERY);
    }

    return allow();
}

SafetyDecision SafetySupervisor::evaluatePrime() const
{
    if ((mFaultLockoutMask & ~FaultLockoutFlags::RESERVOIR_EMPTY) != 0U)
    {
        return reject(SafetyRejectReason::FAULT_LOCKOUT, primaryFaultAnnunciation());
    }

    if (mUsbConnected)
    {
        return reject(SafetyRejectReason::USB_WEAR_INTERLOCK, AnnunciationType::SYSTEM_ISSUE);
    }

    if (mMagneticInterference)
    {
        return reject(SafetyRejectReason::MAGNETIC_INTERFERENCE, AnnunciationType::MAGNETIC_INTERFERENCE);
    }

    if (!mCalibrated)
    {
        return reject(SafetyRejectReason::NOT_CALIBRATED, AnnunciationType::SYSTEM_ISSUE);
    }

    if (mActiveMode != PumpActiveMode::IDLE && mActiveMode != PumpActiveMode::FAULT_LOCKOUT)
    {
        return reject(SafetyRejectReason::PUMP_BUSY);
    }

    if (!mReservoirAttached)
    {
        return reject(SafetyRejectReason::RESERVOIR_DETACHED, AnnunciationType::RESERVOIR_ISSUE);
    }

    return allow();
}

SafetyDecision SafetySupervisor::evaluateRetract() const
{
    if ((mFaultLockoutMask & ~FaultLockoutFlags::RESERVOIR_EMPTY) != 0U)
    {
        return reject(SafetyRejectReason::FAULT_LOCKOUT, primaryFaultAnnunciation());
    }

    if (mMagneticInterference)
    {
        return reject(SafetyRejectReason::MAGNETIC_INTERFERENCE, AnnunciationType::MAGNETIC_INTERFERENCE);
    }

    if (mActiveMode != PumpActiveMode::IDLE && mActiveMode != PumpActiveMode::FAULT_LOCKOUT)
    {
        return reject(SafetyRejectReason::PUMP_BUSY);
    }

    return allow();
}

SafetyDecision SafetySupervisor::evaluateCalibrate() const
{
    const SafetyDecision retractDecision = evaluateRetract();
    if (!retractDecision.allowed)
    {
        return retractDecision;
    }

    if (!mRetracted)
    {
        return reject(SafetyRejectReason::NOT_RETRACTED);
    }

    return allow();
}

SafetyDecision SafetySupervisor::evaluateResume(time_t now)
{
    const SafetyDecision clockDecision = checkClockAndTimestamp(now);
    if (!clockDecision.allowed)
    {
        return clockDecision;
    }
    const SafetyDecision lockoutDecision = checkLockouts(true);
    return lockoutDecision.allowed ? checkReservoirReady() : lockoutDecision;
}

SafetyDecision SafetySupervisor::evaluateStop() const
{
    return allow();
}
