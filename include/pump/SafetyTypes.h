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

namespace FaultLockoutFlags
{
    constexpr uint8_t NONE = 0U;
    constexpr uint8_t STORAGE = 1U << 0;   ///< Non-volatile storage init/corruption lockout
    constexpr uint8_t OCCLUSION = 1U << 1; ///< Persisted occlusion lockout (cleared by ClearOcclusionFault)
    constexpr uint8_t HARDWARE = 1U << 2;  ///< Persisted hardware/motor lockout (cleared by ClearHardwareFault)
    constexpr uint8_t RESERVOIR_EMPTY = 1U
                                        << 3; ///< Persisted empty-reservoir lockout (cleared only by Retract + Prime)
    constexpr uint8_t PERSISTED_MASK = OCCLUSION | HARDWARE | RESERVOIR_EMPTY;
} // namespace FaultLockoutFlags

struct SafetyDecision
{
    bool allowed{false};
    SafetyRejectReason reason{SafetyRejectReason::INVALID_INPUT};
    std::optional<AnnunciationType> annunciation{std::nullopt};
};

struct SafetyLimits
{
    // Compile-time hard clinical ceilings (max of AAPS insulin-resistant/pregnant ceilings;
    // cannot be exceeded by runtime config; per-patient-type profiles tracked in a follow-up issue)
    static constexpr float HARD_MAX_SINGLE_BOLUS_U = 60.0f;
    static constexpr float HARD_MAX_BASAL_RATE_UPH = 25.0f;
    static constexpr float HARD_MAX_HOURLY_DELIVERY_U = 85.0f;
    static constexpr float HARD_MAX_LOW_RESERVOIR_WARNING_U = 100.0f;
    static constexpr int64_t MIN_CLOCK_JUMP_SEC = 60;
    static constexpr int64_t MAX_CLOCK_JUMP_SEC = 3600;

    float maxSingleBolusUnits{15.0f};
    float maxBasalRateUph{5.0f};
    float maxHourlyDeliveryUnits{20.0f};
    float lowReservoirWarningUnits{20.0f};
    int64_t maxClockJumpSec{600};

    /**
     * @brief Validate that all runtime safety limits are finite and within compile-time hard ceilings.
     *
     * @return True if all fields are within valid bounds, false otherwise.
     */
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
        if (!std::isfinite(lowReservoirWarningUnits) || lowReservoirWarningUnits < 0.0f ||
            lowReservoirWarningUnits > HARD_MAX_LOW_RESERVOIR_WARNING_U)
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

    /**
     * @brief Validate that segments are non-empty, strictly ordered from minute 0, and within @p maxBasalRateUph.
     *
     * @param maxBasalRateUph Maximum permitted basal rate in U/h.
     * @return True if the profile is valid, false otherwise.
     */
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

    bool active{false};
    float rateUph{0.0f};
    time_t startTimestamp{0};
    time_t endTimestamp{0};
};

#endif // SAFETY_TYPES_H
