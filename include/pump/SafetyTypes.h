#ifndef SAFETY_TYPES_H
#define SAFETY_TYPES_H

#include <array>
#include <cmath>
#include <control/IdsEnums.h>
#include <cstdint>
#include <ctime>
#include <optional>

enum class SafetyRejectReason : uint8_t
{
    NONE = 0U,
    INVALID_INPUT,
    CLOCK_JUMP,
    FAULT_LOCKOUT,
    USB_WEAR_INTERLOCK,
    RESERVOIR_DETACHED,
    NOT_PRIMED,
    INSUFFICIENT_RESERVOIR,
    PUMP_BUSY,
    EXCEEDS_MAX_SINGLE_BOLUS,
    EXCEEDS_MAX_BASAL_RATE,
    EXCEEDS_MAX_HOURLY_DELIVERY,
    EXCEEDS_MAX_IOB,
    STORAGE_ERROR
};

enum class PumpActiveMode : uint8_t
{
    IDLE = 0U,
    DELIVERING_BOLUS,
    DELIVERING_BASAL,
    PRIMING,
    RETRACTING,
    FAULT_LOCKOUT
};

enum class DeliveryKind : uint8_t
{
    BOLUS = 0U,
    BASAL = 1U
};

struct SafetyDecision
{
    bool allowed{false};
    SafetyRejectReason reason{SafetyRejectReason::INVALID_INPUT};
    std::optional<AnnunciationType> annunciation{std::nullopt};
};

struct SafetyLimits
{
    // Compile-time hard clinical ceilings (cannot be exceeded by runtime config)
    static constexpr float HARD_MAX_SINGLE_BOLUS_U = 25.0f;
    static constexpr float HARD_MAX_BASAL_RATE_UPH = 15.0f;
    static constexpr float HARD_MAX_HOURLY_DELIVERY_U = 35.0f;
    static constexpr float HARD_MAX_IOB_U = 40.0f;
    static constexpr uint16_t MIN_INSULIN_ACTION_MIN = 60U;
    static constexpr uint16_t MAX_INSULIN_ACTION_MIN = 480U;
    static constexpr int64_t MIN_CLOCK_JUMP_SEC = 60;
    static constexpr int64_t MAX_CLOCK_JUMP_SEC = 3600;

    float maxSingleBolusUnits{15.0f};
    float maxBasalRateUph{5.0f};
    float maxHourlyDeliveryUnits{20.0f};
    float maxIobUnits{25.0f};
    uint16_t insulinActionMinutes{180U};
    int64_t maxClockJumpSec{600};

    bool isValid() const
    {
        if (!std::isfinite(maxSingleBolusUnits) || maxSingleBolusUnits <= 0.0f ||
            maxSingleBolusUnits > HARD_MAX_SINGLE_BOLUS_U)
        {
            return false;
        }
        if (!std::isfinite(maxBasalRateUph) || maxBasalRateUph <= 0.0f || maxBasalRateUph > HARD_MAX_BASAL_RATE_UPH)
        {
            return false;
        }
        if (!std::isfinite(maxHourlyDeliveryUnits) || maxHourlyDeliveryUnits <= 0.0f ||
            maxHourlyDeliveryUnits > HARD_MAX_HOURLY_DELIVERY_U)
        {
            return false;
        }
        if (!std::isfinite(maxIobUnits) || maxIobUnits <= 0.0f || maxIobUnits > HARD_MAX_IOB_U)
        {
            return false;
        }
        if (insulinActionMinutes < MIN_INSULIN_ACTION_MIN || insulinActionMinutes > MAX_INSULIN_ACTION_MIN)
        {
            return false;
        }
        if (maxClockJumpSec < MIN_CLOCK_JUMP_SEC || maxClockJumpSec > MAX_CLOCK_JUMP_SEC)
        {
            return false;
        }
        return true;
    }
};

struct BasalSegment
{
    uint16_t startMinuteOfDay{0U}; // 0..1439
    float rateUph{0.0f};
};

struct BasalProfile
{
    static constexpr uint8_t MAX_SEGMENTS = 24U;
    static constexpr uint16_t MINUTES_PER_DAY = 1440U;

    std::array<BasalSegment, MAX_SEGMENTS> segments{};
    uint8_t segmentCount{0U};

    bool isValid(float maxBasalRateUph = SafetyLimits::HARD_MAX_BASAL_RATE_UPH) const
    {
        if (segmentCount == 0U || segmentCount > MAX_SEGMENTS)
        {
            return false;
        }
        if (!std::isfinite(maxBasalRateUph) || maxBasalRateUph <= 0.0f)
        {
            return false;
        }
        if (segments[0].startMinuteOfDay != 0U)
        {
            return false;
        }
        for (uint8_t i = 0U; i < segmentCount; ++i)
        {
            const BasalSegment &seg = segments[i];
            if (seg.startMinuteOfDay >= MINUTES_PER_DAY)
            {
                return false;
            }
            if (i > 0U && seg.startMinuteOfDay <= segments[i - 1U].startMinuteOfDay)
            {
                return false;
            }
            if (!std::isfinite(seg.rateUph) || seg.rateUph < 0.0f || seg.rateUph > maxBasalRateUph)
            {
                return false;
            }
        }
        return true;
    }
};

struct TempBasalRate
{
    static constexpr uint16_t MAX_DURATION_MINUTES = 1440U;
    static constexpr uint16_t MAX_PERCENTAGE = 500U;

    bool active{false};
    bool isPercentage{false};
    float rateUph{0.0f};
    uint16_t percentage{100U};
    time_t startTimestamp{0};
    time_t endTimestamp{0};
};

#endif // SAFETY_TYPES_H
