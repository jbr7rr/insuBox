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

class SafetySupervisor
{
public:
    SafetySupervisor(const IClock &clock, const DeliveryLedger &ledger);

    bool setLimits(const SafetyLimits &limits);
    const SafetyLimits &getLimits() const
    {
        return mLimits;
    }

    void setActiveMode(PumpActiveMode mode);
    PumpActiveMode getActiveMode() const
    {
        return mActiveMode;
    }

    void setReservoirState(bool attached, bool levelKnown, float levelUnits);
    bool isReservoirAttached() const
    {
        return mReservoirAttached;
    }
    bool isReservoirLevelKnown() const
    {
        return mReservoirLevelKnown;
    }
    float getReservoirLevelUnits() const
    {
        return mReservoirLevelUnits;
    }

    void setPrimed(bool primed);
    bool isPrimed() const
    {
        return mPrimed;
    }

    void setUsbConnected(bool connected);
    bool isUsbConnected() const
    {
        return mUsbConnected;
    }

    void setFaultLockout(bool faulted);
    bool isFaulted() const
    {
        return mActiveMode == PumpActiveMode::FAULT_LOCKOUT;
    }

    void seedMinValidTimestamp(time_t minTimestamp);
    bool isClockJumpLatched() const
    {
        return mClockJumpLatched;
    }
    bool hasSeenClock() const
    {
        return mLastSeenTimestamp > 0;
    }
    ClockSyncResult syncClock(time_t now);
    bool acknowledgeClockJump(time_t newReferenceTimestamp);

    SafetyDecision evaluateBolus(float amountUnits, time_t requestTimestamp);
    SafetyDecision evaluateBasalMicroBolus(float amountUnits, time_t now);
    SafetyDecision evaluateTempBasal(float rateUph, uint16_t durationMinutes, time_t now);
    SafetyDecision evaluateBasalProfile(const BasalProfile &profile) const;
    SafetyDecision evaluatePrime() const;
    SafetyDecision evaluateRetract() const;
    SafetyDecision evaluateStop() const;

private:
    static constexpr int64_t ONE_HOUR_SECONDS = 3600;
    static constexpr int64_t BACKWARD_SYNC_TOLERANCE_SEC = 60;
    static constexpr time_t MIN_PLAUSIBLE_EPOCH =
        1672531200; // 2023-01-01 00:00:00 UTC (distinguishes unsynced 1970 RTC)
    static constexpr float VOLUME_EPSILON_U = 1e-4f;

    SafetyDecision checkClockAndTimestamp(time_t now);
    SafetyDecision checkCommonDeliveryPreconditions(float amountUnits, time_t now);
    SafetyDecision checkCumulativeDeliveryCaps(float amountUnits, time_t now) const;

    const IClock &mClock;
    const DeliveryLedger &mLedger;
    SafetyLimits mLimits{};

    PumpActiveMode mActiveMode{PumpActiveMode::IDLE};
    bool mReservoirAttached{false};
    bool mReservoirLevelKnown{false};
    float mReservoirLevelUnits{0.0f};
    bool mPrimed{false};
    bool mUsbConnected{false};
    bool mClockJumpLatched{false};
    time_t mMinValidTimestamp{0};
    time_t mLastSeenTimestamp{0};
    int64_t mLastSeenUptimeSec{0};
};

#endif // SAFETY_SUPERVISOR_H
