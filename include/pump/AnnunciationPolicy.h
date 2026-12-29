#ifndef ANNUNCIATION_POLICY_H
#define ANNUNCIATION_POLICY_H

#include <control/IdsEnums.h>
#include <cstdint>

/**
 * @brief Severity tier for pump annunciations shared by Class C audio and HMI display.
 */
enum class AnnunciationSeverity : uint8_t
{
    INFO = 0U,
    WARNING,
    CRITICAL
};

/**
 * @brief Rules for annunciations shared by the pump screen and the Bluetooth interface.
 */
namespace annunciation_policy
{
    /// An alarm is never silent for longer than this while its cause is still there.
    constexpr int64_t SNOOZE_SEC = 120;

    /**
     * @brief Rank an annunciation by how serious it is.
     *
     * @param type Annunciation type.
     * @return Priority; a higher value is shown first.
     */
    constexpr uint8_t priority(AnnunciationType type)
    {
        switch (type)
        {
        case AnnunciationType::OCCLUSION_DETECTED:
            return 100U;
        case AnnunciationType::MAGNETIC_FAULT:
            return 96U;
        case AnnunciationType::MECHANICAL_ISSUE:
            return 95U;
        case AnnunciationType::SYSTEM_ISSUE:
            return 92U;
        case AnnunciationType::RESERVOIR_EMPTY:
            return 90U;
        case AnnunciationType::BATTERY_EMPTY:
            return 88U;
        case AnnunciationType::RESERVOIR_ISSUE:
            return 85U;
        case AnnunciationType::INFUSION_SET_DETACHED:
            return 84U;
        case AnnunciationType::MAGNETIC_INTERFERENCE:
            return 75U;
        case AnnunciationType::INFUSION_SET_INCOMPLETE:
            return 70U;
        case AnnunciationType::PRIMING_ISSUE:
            return 68U;
        case AnnunciationType::DATE_TIME_ISSUE:
            return 65U;
        case AnnunciationType::MAX_DELIVERY:
            return 60U;
        case AnnunciationType::RESERVOIR_LOW:
            return 55U;
        case AnnunciationType::BATTERY_LOW:
            return 50U;
        case AnnunciationType::POWER_SOURCE_INSUFFICIENT:
            return 48U;
        case AnnunciationType::TEMPERATURE_OUT_OF_RANGE:
        case AnnunciationType::TEMPERATURE:
            return 45U;
        case AnnunciationType::AIR_PRESSURE_OUT_OF_RANGE:
            return 42U;
        case AnnunciationType::BOLUS_CANCELED:
            return 25U;
        case AnnunciationType::TBR_CANCELED:
            return 20U;
        case AnnunciationType::TBR_OVER:
            return 15U;
        case AnnunciationType::BATTERY_MEDIUM:
            return 10U;
        case AnnunciationType::BATTERY_FULL:
            return 5U;
        default:
            return 40U;
        }
    }

    /**
     * @brief Classify an annunciation into its severity tier.
     *
     * @param type Annunciation type.
     * @return Severity tier (`CRITICAL`, `WARNING`, or `INFO`).
     */
    constexpr AnnunciationSeverity severity(AnnunciationType type)
    {
        switch (type)
        {
        case AnnunciationType::OCCLUSION_DETECTED:
        case AnnunciationType::MAGNETIC_FAULT:
        case AnnunciationType::MECHANICAL_ISSUE:
        case AnnunciationType::SYSTEM_ISSUE:
        case AnnunciationType::RESERVOIR_EMPTY:
        case AnnunciationType::BATTERY_EMPTY:
        case AnnunciationType::RESERVOIR_ISSUE:
        case AnnunciationType::INFUSION_SET_DETACHED:
            return AnnunciationSeverity::CRITICAL;

        case AnnunciationType::MAGNETIC_INTERFERENCE:
        case AnnunciationType::INFUSION_SET_INCOMPLETE:
        case AnnunciationType::PRIMING_ISSUE:
        case AnnunciationType::DATE_TIME_ISSUE:
        case AnnunciationType::MAX_DELIVERY:
        case AnnunciationType::RESERVOIR_LOW:
        case AnnunciationType::BATTERY_LOW:
        case AnnunciationType::POWER_SOURCE_INSUFFICIENT:
        case AnnunciationType::TEMPERATURE_OUT_OF_RANGE:
        case AnnunciationType::TEMPERATURE:
        case AnnunciationType::AIR_PRESSURE_OUT_OF_RANGE:
            return AnnunciationSeverity::WARNING;

        case AnnunciationType::BOLUS_CANCELED:
        case AnnunciationType::TBR_CANCELED:
        case AnnunciationType::TBR_OVER:
        case AnnunciationType::BATTERY_MEDIUM:
        case AnnunciationType::BATTERY_FULL:
            return AnnunciationSeverity::INFO;

        default:
            return AnnunciationSeverity::WARNING;
        }
    }

    /**
     * @brief Check whether an annunciation is a one-shot notice that is gone once it is acknowledged.
     *
     * @param type Annunciation type.
     * @return True for notices, false for conditions that stay active until their cause is gone.
     */
    constexpr bool clearsOnAcknowledge(AnnunciationType type)
    {
        switch (type)
        {
        case AnnunciationType::MAX_DELIVERY:
        case AnnunciationType::BOLUS_CANCELED:
        case AnnunciationType::TBR_CANCELED:
        case AnnunciationType::TBR_OVER:
        case AnnunciationType::BATTERY_MEDIUM:
        case AnnunciationType::BATTERY_FULL:
            return true;
        default:
            return false;
        }
    }
} // namespace annunciation_policy

#endif // ANNUNCIATION_POLICY_H
