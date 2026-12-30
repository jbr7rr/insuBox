#ifndef SAFETY_SUPERVISOR_H
#define SAFETY_SUPERVISOR_H

#include <cstdint>
#include <ctime>
#include <pump/DeliveryLedger.h>
#include <pump/SafetyTypes.h>
#include <utils/IClock.h>

struct ClockSyncResult
{
    bool jumpLatched{false};
    int64_t shiftDeltaSec{0};
};

/**
 * @brief Class C delivery safety gatekeeper enforcing limits, interlocks, and clock monotonicity.
 */
class SafetySupervisor
{
public:
    /// Any earlier time means the clock was never set.
    static constexpr time_t MIN_PLAUSIBLE_EPOCH =
        1672531200; // 2023-01-01 00:00:00 UTC (distinguishes unsynced 1970 RTC)

    /**
     * @brief Construct a SafetySupervisor bound to a clock and delivery ledger.
     *
     * @param clock Wall-clock and monotonic uptime provider.
     * @param ledger Persistent delivery ledger queried for cumulative hourly delivery.
     */
    SafetySupervisor(const IClock &clock, const DeliveryLedger &ledger);

    /**
     * @brief Validate and apply updated therapy safety limits.
     *
     * @param limits Candidate safety limits checked against compile-time `HARD_MAX_*` ceilings.
     * @return True if limits are valid and applied, false otherwise.
     */
    bool setLimits(const SafetyLimits &limits);

    /**
     * @brief Return the currently enforced safety limits.
     *
     * @return Const reference to the active `SafetyLimits`.
     */
    const SafetyLimits &getLimits() const
    {
        return mLimits;
    }

    /**
     * @brief Update the active pump operational mode.
     *
     * @param mode New `PumpActiveMode`.
     */
    void setActiveMode(PumpActiveMode mode);

    /**
     * @brief Return the current pump operational mode.
     *
     * @return Active `PumpActiveMode`.
     */
    PumpActiveMode getActiveMode() const
    {
        return mActiveMode;
    }

    /**
     * @brief Update the cached reservoir attachment and volume measurement state.
     *
     * @param attached True if a reservoir is physically attached.
     * @param levelKnown True if the reservoir volume reading is valid.
     * @param levelUnits Measured remaining insulin in Units.
     */
    void setReservoirState(bool attached, bool levelKnown, float levelUnits);

    /**
     * @brief Check whether a reservoir is currently attached.
     *
     * @return True if attached, false otherwise.
     */
    bool isReservoirAttached() const
    {
        return mReservoirAttached;
    }

    /**
     * @brief Check whether the reservoir volume reading is known.
     *
     * @return True if the reservoir level is valid, false otherwise.
     */
    bool isReservoirLevelKnown() const
    {
        return mReservoirLevelKnown;
    }

    /**
     * @brief Return the last reported reservoir volume in Units.
     *
     * @return Remaining insulin in Units.
     */
    float getReservoirLevelUnits() const
    {
        return mReservoirLevelUnits;
    }

    /**
     * @brief Update whether the infusion set / reservoir is primed.
     *
     * @param primed True if primed and ready for therapy, false otherwise.
     */
    void setPrimed(bool primed);

    /**
     * @brief Check whether the pump is currently primed.
     *
     * @return True if primed, false otherwise.
     */
    bool isPrimed() const
    {
        return mPrimed;
    }

    /**
     * @brief Update whether the Hall position sensor array has passed its calibration self-test.
     *
     * @param calibrated True if a validated calibration LUT is active, false otherwise.
     */
    void setCalibrated(bool calibrated);

    /**
     * @brief Check whether the pump has a validated Hall sensor calibration LUT.
     *
     * @return True if calibrated, false otherwise.
     */
    bool isCalibrated() const
    {
        return mCalibrated;
    }

    /**
     * @brief Update whether the plunger is currently confirmed retracted at the home stop.
     *
     * @param retracted True after a completed retract, false after any forward motion or reboot.
     */
    void setPlungerRetracted(bool retracted);

    /**
     * @brief Check whether the plunger is currently confirmed retracted at the home stop.
     *
     * @return True if retracted, false otherwise.
     */
    bool isPlungerRetracted() const
    {
        return mPlungerRetracted;
    }

    /**
     * @brief Update the USB-C wear-interlock connection state.
     *
     * @param connected True when USB VBUS is present (blocks therapy), false when disconnected.
     */
    void setUsbConnected(bool connected);

    /**
     * @brief Check whether USB VBUS is currently connected.
     *
     * @return True if USB is connected, false otherwise.
     */
    bool isUsbConnected() const
    {
        return mUsbConnected;
    }

    /**
     * @brief Update transient stray magnetic field interference pause state.
     *
     * @param active True while stray magnetic field interference blocks delivery fail-closed.
     */
    void setMagneticInterference(bool active);

    /**
     * @brief Check whether transient stray magnetic field interference is currently active.
     *
     * @return True if magnetic interference is blocking delivery, false otherwise.
     */
    bool isMagneticInterference() const
    {
        return mMagneticInterference;
    }

    /**
     * @brief Latch one or more fault lockout flags (`FaultLockoutFlags`).
     *
     * @param faultFlags Bitmask of fault flags to latch.
     */
    void latchFault(uint8_t faultFlags);

    /**
     * @brief Clear one or more fault lockout flags (`FaultLockoutFlags`).
     *
     * @param faultFlags Bitmask of fault flags to clear.
     */
    void clearFault(uint8_t faultFlags);

    /**
     * @brief Return the active fault lockout bitmask (`FaultLockoutFlags`).
     *
     * @return Bitmask of latched fault lockouts.
     */
    uint8_t getFaultLockoutMask() const
    {
        return mFaultLockoutMask;
    }

    /**
     * @brief Check whether a specific fault lockout flag is latched.
     *
     * @param faultFlag Flag bit to check.
     * @return True if @p faultFlag is latched, false otherwise.
     */
    bool hasFault(uint8_t faultFlag) const
    {
        return (mFaultLockoutMask & faultFlag) != 0U;
    }

    /**
     * @brief Check whether any fault lockout is currently active.
     *
     * @return True if one or more fault lockouts are latched, false otherwise.
     */
    bool isFaulted() const
    {
        return mFaultLockoutMask != FaultLockoutFlags::NONE;
    }

    /**
     * @brief Check whether the reservoir volume is at or below the configured low-reservoir warning threshold.
     *
     * @return True if attached, known, above 0 U, and at or below `lowReservoirWarningUnits`.
     */
    bool isReservoirLow() const;

    /**
     * @brief Check whether the reservoir volume has reached the hard 0 U empty floor.
     *
     * @return True if attached, known, and at or below 0 U.
     */
    bool isReservoirEmpty() const;

    /**
     * @brief Seed the minimum plausible wall-clock floor from persisted ledger history at boot.
     *
     * @param minTimestamp Newest persisted delivery timestamp in UTC seconds.
     */
    void seedMinValidTimestamp(time_t minTimestamp);

    /**
     * @brief Check whether a wall-clock jump lockout is currently latched.
     *
     * @return True if a clock jump is latched and awaiting acknowledgment, false otherwise.
     */
    bool isClockJumpLatched() const
    {
        return mClockJumpLatched;
    }

    /**
     * @brief Check whether the supervisor has observed a plausible wall-clock timestamp since boot.
     *
     * @return True if a valid clock reference has been established, false otherwise.
     */
    bool hasSeenClock() const
    {
        return mLastSeenTimestamp > 0;
    }

    /**
     * @brief Check whether the clock is good enough to deliver by.
     *
     * @param now Current wall-clock time in UTC seconds.
     * @return False while the time is not valid or no time zone has been set: the basal schedule needs both.
     */
    bool isClockReady(time_t now) const;

    /**
     * @brief Check whether the UTC time can be trusted, whatever the time zone is.
     *
     * @param now Current wall-clock time in UTC seconds.
     * @return False while a clock jump is latched or the clock has not been set since boot.
     */
    bool isTimeValid(time_t now) const;

    /**
     * @brief Refuse all insulin until the user resumes. Prime and retract stay possible.
     *
     * @param stopped True while the user has stopped the therapy.
     */
    void setTherapyStopped(bool stopped)
    {
        mTherapyStopped = stopped;
    }

    /**
     * @brief Check whether the user has stopped the therapy.
     */
    bool isTherapyStopped() const
    {
        return mTherapyStopped;
    }

    /**
     * @brief Tell whether a time zone has been set. Nothing is delivered without one.
     *
     * @param known True if the pump has a time zone.
     */
    void setTimeZoneKnown(bool known)
    {
        mTimeZoneKnown = known;
    }

    /**
     * @brief Check whether anything blocks all insulin delivery, with the same checks as a real delivery.
     *
     * @details A busy pump and the dose limits do not count: they only refuse or postpone a single dose.
     *
     * @param now Current wall-clock time in UTC seconds.
     * @return True if the pump can deliver.
     */
    bool isDeliveryReady(time_t now) const;

    /**
     * @brief Compare current wall clock against monotonic uptime to detect drift or jumps.
     *
     * @param now Current UTC wall-clock timestamp in seconds.
     * @return `ClockSyncResult` indicating whether a jump was latched and any timestamp shift delta in seconds.
     */
    ClockSyncResult syncClock(time_t now);

    /**
     * @brief Clear a latched clock jump after explicit user/client acknowledgment.
     *
     * @param newReferenceTimestamp Trusted UTC wall-clock timestamp to anchor future checks.
     * @return True if the timestamp is plausible and the latch was cleared, false otherwise.
     */
    bool acknowledgeClockJump(time_t newReferenceTimestamp);

    /**
     * @brief Evaluate whether a user or AID bolus request is safe to execute.
     *
     * @param amountUnits Requested bolus volume in Units.
     * @param requestTimestamp Timestamp associated with the request.
     * @return `SafetyDecision` allowing or rejecting delivery with a specific `SafetyRejectionReason`.
     */
    SafetyDecision evaluateBolus(float amountUnits, time_t requestTimestamp);

    /**
     * @brief Evaluate whether a scheduled basal micro-bolus is safe to execute.
     *
     * @param amountUnits Requested basal micro-bolus volume in Units.
     * @param now Current UTC wall-clock timestamp in seconds.
     * @return `SafetyDecision` allowing or rejecting delivery.
     */
    SafetyDecision evaluateBasalMicroBolus(float amountUnits, time_t now);

    /**
     * @brief Evaluate whether a temporary basal rate request is safe to start.
     *
     * @param rateUph Requested temporary basal rate in U/h.
     * @param durationMinutes Requested duration in minutes.
     * @param now Current UTC wall-clock timestamp in seconds.
     * @return `SafetyDecision` allowing or rejecting the TBR request.
     */
    SafetyDecision evaluateTempBasal(float rateUph, uint16_t durationMinutes, time_t now);

    /**
     * @brief Validate a candidate 24-hour basal profile against safety limits.
     *
     * @param profile Basal profile to validate.
     * @return `SafetyDecision` allowing or rejecting the profile.
     */
    SafetyDecision evaluateBasalProfile(const BasalProfile &profile) const;

    /**
     * @brief Evaluate whether a prime command is permitted in the current state.
     *
     * @return `SafetyDecision` allowing or rejecting the prime command.
     */
    SafetyDecision evaluatePrime() const;

    /**
     * @brief Evaluate whether a plunger retract command is permitted in the current state.
     *
     * @return `SafetyDecision` allowing or rejecting the retract command.
     */
    SafetyDecision evaluateRetract() const;

    /**
     * @brief Evaluate whether an explicit Hall sensor calibration command is permitted.
     *
     * Mirrors `evaluateRetract()` (USB connected, uncalibrated, and `RESERVOIR_EMPTY` are allowed)
     * and additionally requires the plunger to be confirmed retracted at home.
     *
     * @return `SafetyDecision` allowing or rejecting the calibration command.
     */
    SafetyDecision evaluateCalibrate() const;

    /**
     * @brief Check whether insulin could be delivered if the user had not stopped the therapy.
     *
     * @param now Current wall-clock time in UTC seconds.
     * @return `SafetyDecision` with the first other reason that blocks delivery.
     */
    SafetyDecision evaluateResume(time_t now);

    /**
     * @brief Evaluate whether a stop command is permitted (always allowed as a safety-critical abort).
     *
     * @return `SafetyDecision` allowing the stop command.
     */
    SafetyDecision evaluateStop() const;

private:
    static constexpr int64_t ONE_HOUR_SECONDS = 3600;
    static constexpr int64_t BACKWARD_SYNC_TOLERANCE_SEC = 60;
    static constexpr float VOLUME_EPSILON_U = 1e-4f;

    SafetyDecision checkClockAndTimestamp(time_t now);
    SafetyDecision checkCommonDeliveryPreconditions(float amountUnits, time_t now);
    SafetyDecision checkLockouts(bool ignoreTherapyStop = false) const;
    SafetyDecision checkReservoirReady() const;
    SafetyDecision checkCumulativeDeliveryCaps(float amountUnits, time_t now) const;
    AnnunciationType primaryFaultAnnunciation() const;

    const IClock &mClock;
    const DeliveryLedger &mLedger;
    SafetyLimits mLimits{};

    PumpActiveMode mActiveMode{PumpActiveMode::IDLE};
    uint8_t mFaultLockoutMask{FaultLockoutFlags::NONE};
    bool mReservoirAttached{false};
    bool mReservoirLevelKnown{false};
    float mReservoirLevelUnits{0.0f};
    bool mPrimed{false};
    bool mCalibrated{false};
    bool mPlungerRetracted{false};
    bool mUsbConnected{false};
    bool mMagneticInterference{false};
    bool mClockJumpLatched{false};
    bool mTimeZoneKnown{false};
    bool mTherapyStopped{false};
    time_t mMinValidTimestamp{0};
    time_t mLastSeenTimestamp{0};
    int64_t mLastSeenUptimeSec{0};
};

#endif // SAFETY_SUPERVISOR_H
