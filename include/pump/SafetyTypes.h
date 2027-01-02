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
    NOT_CALIBRATED,
    RESERVOIR_DETACHED,
    NOT_PRIMED,
    INSUFFICIENT_RESERVOIR,
    PUMP_BUSY,
    EXCEEDS_MAX_SINGLE_BOLUS,
    EXCEEDS_MAX_BASAL_RATE,
    EXCEEDS_MAX_HOURLY_DELIVERY,
    STORAGE_ERROR,
    TIME_ZONE_NOT_SET,
    THERAPY_STOPPED,        ///< The user stopped the therapy
    UNKNOWN_BOLUS_ID,       ///< Not the bolus that is running
    CANCELED,               ///< Stopped before it started
    TBR_ACTIVE,             ///< A new temp basal was asked for while one is running
    NO_ACTIVE_TBR,          ///< There is no temp basal to change or cancel
    REQUEST_TOO_OLD,        ///< Waited too long, the sender may have tried again already
    BELOW_MIN_BOLUS,        ///< Less than the pump can deliver reliably
    NO_ACTIVE_ANNUNCIATION, ///< Annunciation is no longer active or already changed
    MAGNETIC_INTERFERENCE,  ///< Stray magnetic field detected; delivery paused fail-closed
    PLUNGER_NOT_RETRACTED,  ///< Plunger must be retracted before calibration
    STALE_REQUEST           ///< The template or its revision changed after the editor opened
};

enum class PumpActiveMode : uint8_t
{
    IDLE = 0U,
    DELIVERING_BOLUS,
    DELIVERING_BASAL,
    PRIMING,
    RETRACTING,
    CALIBRATING,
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
    constexpr uint8_t MAGNETIC = 1U << 4;     ///< Persisted magnetic fault lockout (cleared by ClearMagneticFault)
    constexpr uint8_t PERSISTED_MASK = OCCLUSION | HARDWARE | RESERVOIR_EMPTY | MAGNETIC;
} // namespace FaultLockoutFlags

struct SafetyDecision
{
    bool allowed{false};
    SafetyRejectReason reason{SafetyRejectReason::INVALID_INPUT};
    std::optional<AnnunciationType> annunciation{std::nullopt};
};

enum class PatientType : uint8_t
{
    CHILD = 0U,            ///< Pediatric safety ceilings (5 U bolus, 2 U/h basal, 7 U/h hourly)
    ADULT = 1U,            ///< Standard adult safety ceilings (17 U bolus, 10 U/h basal, 27 U/h hourly)
    INSULIN_RESISTANT = 2U ///< High-dose / pregnancy ceilings (60 U bolus, 25 U/h basal, 85 U/h hourly)
};

struct PatientTypeCeilings
{
    float maxSingleBolusUnits{0.0f};
    float maxBasalRateUph{0.0f};
    float maxHourlyDeliveryUnits{0.0f};
};

struct SafetyLimits
{
    // Compile-time hard clinical ceilings (max of AAPS insulin-resistant/pregnant ceilings;
    // cannot be exceeded by runtime config)
    static constexpr float MIN_BOLUS_UNITS = 0.05f; ///< The motor cannot deliver much less.
    static constexpr float HARD_MAX_SINGLE_BOLUS_U = 60.0f;
    static constexpr float HARD_MAX_BASAL_RATE_UPH = 25.0f;
    static constexpr float HARD_MAX_HOURLY_DELIVERY_U = 85.0f;
    static constexpr float HARD_MAX_LOW_RESERVOIR_WARNING_U = 100.0f;
    static constexpr int64_t MIN_CLOCK_JUMP_SEC = 60;
    static constexpr int64_t MAX_CLOCK_JUMP_SEC = 3600;

    PatientType patientType{PatientType::ADULT};
    float maxSingleBolusUnits{15.0f};
    float maxBasalRateUph{5.0f};
    float maxHourlyDeliveryUnits{20.0f};
    float lowReservoirWarningUnits{20.0f};
    int64_t maxClockJumpSec{600};

    /**
     * @brief Check whether a `PatientType` enum value is one of the defined clinical tiers.
     *
     * @param type Patient type enum value to validate.
     * @return True if @p type is `CHILD`, `ADULT`, or `INSULIN_RESISTANT`.
     */
    static constexpr bool isValidPatientType(PatientType type)
    {
        return type == PatientType::CHILD || type == PatientType::ADULT || type == PatientType::INSULIN_RESISTANT;
    }

    /**
     * @brief Return the hard clinical ceiling values for a given `PatientType`.
     *
     * @param type Patient type tier.
     * @return Per-tier hard ceiling limits (defaults to `CHILD` if an invalid value is passed).
     */
    static constexpr PatientTypeCeilings ceilingsFor(PatientType type)
    {
        switch (type)
        {
        case PatientType::CHILD:
            return PatientTypeCeilings{5.0f, 2.0f, 7.0f};
        case PatientType::ADULT:
            return PatientTypeCeilings{17.0f, 10.0f, 27.0f};
        case PatientType::INSULIN_RESISTANT:
            return PatientTypeCeilings{HARD_MAX_SINGLE_BOLUS_U, HARD_MAX_BASAL_RATE_UPH, HARD_MAX_HOURLY_DELIVERY_U};
        default:
            return PatientTypeCeilings{5.0f, 2.0f, 7.0f};
        }
    }

    /**
     * @brief Return conservative default `SafetyLimits` for a given `PatientType`.
     *
     * @param type Patient type tier.
     * @return Default `SafetyLimits` within the tier's hard ceilings.
     */
    static constexpr SafetyLimits defaultsFor(PatientType type)
    {
        SafetyLimits limits{};
        switch (type)
        {
        case PatientType::CHILD:
            limits.patientType = PatientType::CHILD;
            limits.maxSingleBolusUnits = 3.0f;
            limits.maxBasalRateUph = 1.5f;
            limits.maxHourlyDeliveryUnits = 5.0f;
            return limits;
        case PatientType::ADULT:
            limits.patientType = PatientType::ADULT;
            limits.maxSingleBolusUnits = 15.0f;
            limits.maxBasalRateUph = 5.0f;
            limits.maxHourlyDeliveryUnits = 20.0f;
            return limits;
        case PatientType::INSULIN_RESISTANT:
            limits.patientType = PatientType::INSULIN_RESISTANT;
            limits.maxSingleBolusUnits = 25.0f;
            limits.maxBasalRateUph = 12.0f;
            limits.maxHourlyDeliveryUnits = 37.0f;
            return limits;
        default:
            limits.patientType = PatientType::CHILD;
            limits.maxSingleBolusUnits = 3.0f;
            limits.maxBasalRateUph = 1.5f;
            limits.maxHourlyDeliveryUnits = 5.0f;
            return limits;
        }
    }

    /**
     * @brief Check whether applying this configuration raises any insulin limit or patient tier above @p previous.
     *
     * @param previous Currently active `SafetyLimits`.
     * @return True if patient tier or any insulin delivery cap increases, requiring hold-to-confirm.
     */
    bool raisesRiskComparedTo(const SafetyLimits &previous) const
    {
        constexpr float EPS = 0.001f;
        if (static_cast<uint8_t>(patientType) > static_cast<uint8_t>(previous.patientType))
        {
            return true;
        }
        return (maxSingleBolusUnits > previous.maxSingleBolusUnits + EPS) ||
               (maxBasalRateUph > previous.maxBasalRateUph + EPS) ||
               (maxHourlyDeliveryUnits > previous.maxHourlyDeliveryUnits + EPS);
    }

    /**
     * @brief Validate that all runtime safety limits are finite and within the selected tier's hard ceilings.
     *
     * @return True if all fields are within valid bounds, false otherwise.
     */
    bool isValid() const
    {
        if (!isValidPatientType(patientType))
        {
            return false;
        }
        const PatientTypeCeilings ceilings = ceilingsFor(patientType);
        if (!std::isfinite(maxSingleBolusUnits) || maxSingleBolusUnits <= 0.0f ||
            maxSingleBolusUnits > ceilings.maxSingleBolusUnits)
        {
            return false;
        }
        if (!std::isfinite(maxBasalRateUph) || maxBasalRateUph <= 0.0f || maxBasalRateUph > ceilings.maxBasalRateUph)
        {
            return false;
        }
        if (!std::isfinite(maxHourlyDeliveryUnits) || maxHourlyDeliveryUnits <= 0.0f ||
            maxHourlyDeliveryUnits > ceilings.maxHourlyDeliveryUnits)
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

    /**
     * @brief Compute the total daily basal delivery in units across 24 hours.
     *
     * @return Total daily basal units (0.0f if empty or invalid segment count).
     */
    float totalDailyUnits() const
    {
        if (segmentCount == 0U || segmentCount > MAX_SEGMENTS)
        {
            return 0.0f;
        }
        float total = 0.0f;
        for (uint8_t i = 0U; i < segmentCount; ++i)
        {
            const uint16_t startMin = segments[i].startMinuteOfDay;
            const uint16_t endMin = (i + 1U < segmentCount) ? segments[i + 1U].startMinuteOfDay : MINUTES_PER_DAY;
            if (endMin > startMin && std::isfinite(segments[i].rateUph) && segments[i].rateUph > 0.0f)
            {
                total += segments[i].rateUph * (static_cast<float>(endMin - startMin) / 60.0f);
            }
        }
        return total;
    }
};

/**
 * @brief Fixed set of configurable basal profile templates.
 *
 * Template numbers are 1-based (`1..COUNT`). A profile with zero segments is unconfigured. Inactive profiles may
 * exceed the current runtime limit after that limit is reduced; activation clamps only the selected profile.
 */
struct BasalProfileTemplates
{
    static constexpr uint8_t COUNT = 3U;
    static constexpr uint8_t NO_ACTIVE_TEMPLATE = 0U;
    static constexpr uint8_t DEFAULT_TEMPLATE_NUMBER = 1U;
    static constexpr uint8_t VALID_MASK = static_cast<uint8_t>((1U << COUNT) - 1U);

    std::array<BasalProfile, COUNT> profiles{};
    uint8_t activeTemplate{DEFAULT_TEMPLATE_NUMBER};

    /**
     * @brief Check whether a template number selects an available slot.
     *
     * @param templateNumber 1-based template number.
     * @return True for `1..COUNT`, false otherwise.
     */
    static constexpr bool isValidTemplateNumber(uint8_t templateNumber)
    {
        return templateNumber >= 1U && templateNumber <= COUNT;
    }

    /**
     * @brief Check whether a basal template is currently active.
     *
     * @return True when `activeTemplate` selects a valid slot, false when none is active.
     */
    constexpr bool hasActiveTemplate() const
    {
        return isValidTemplateNumber(activeTemplate);
    }

    /**
     * @brief Return the bit mask for a template number.
     *
     * @param templateNumber Valid 1-based template number.
     * @return Bit `(templateNumber - 1)`, or zero for an invalid number.
     */
    static constexpr uint8_t maskFor(uint8_t templateNumber)
    {
        return isValidTemplateNumber(templateNumber) ? static_cast<uint8_t>(1U << (templateNumber - 1U)) : 0U;
    }

    /**
     * @brief Access one template slot.
     *
     * @param templateNumber Valid 1-based template number.
     * @return Const reference to the selected profile.
     */
    const BasalProfile &slot(uint8_t templateNumber) const
    {
        return profiles[templateNumber - 1U];
    }

    /**
     * @brief Access one mutable template slot.
     *
     * @param templateNumber Valid 1-based template number.
     * @return Reference to the selected profile.
     */
    BasalProfile &slot(uint8_t templateNumber)
    {
        return profiles[templateNumber - 1U];
    }

    /**
     * @brief Return the one source of truth for the active profile, or an empty profile when none is active.
     *
     * @return Const reference to the active profile, or an empty `BasalProfile` when `activeTemplate == 0`.
     */
    const BasalProfile &activeProfile() const
    {
        static constexpr BasalProfile EMPTY_PROFILE{};
        return hasActiveTemplate() ? profiles[activeTemplate - 1U] : EMPTY_PROFILE;
    }

    /**
     * @brief Return which slots contain configured profiles.
     *
     * @return Bit `(templateNumber - 1)` for every configured slot.
     */
    uint8_t configuredMask() const
    {
        uint8_t mask = 0U;
        for (uint8_t i = 0U; i < COUNT; ++i)
        {
            mask |= (profiles[i].segmentCount > 0U) ? static_cast<uint8_t>(1U << i) : 0U;
        }
        return mask;
    }
};

/**
 * @brief Durable effects of one basal-template commit, used for scheduler and history synchronization.
 */
struct BasalTemplateCommit
{
    uint8_t changedProfilesMask{0U}; ///< Configured profiles whose full time blocks must be logged.
    bool activeChanged{false};       ///< The committed active template number changed.
    uint32_t revision{0U};           ///< Runtime template revision after the operation.
};

/**
 * @brief Insulin delivered in a period, split by kind.
 */
struct InsulinTotals
{
    float bolusUnits{0.0f};
    float basalUnits{0.0f};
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
