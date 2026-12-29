#ifndef PUMP_TYPES_H
#define PUMP_TYPES_H

#include <cstdint>

/**
 * @brief Therapy delivery control state shared by the pump core and external interfaces.
 */
enum class TherapyControlState : uint8_t
{
    UNDETERMINED = 0x0F,
    STOP = 0x33,
    PAUSE = 0x3C,
    RUN = 0x55
};

/**
 * @brief Mechanical/operational state of the pump mechanism.
 */
enum class OperationalState : uint8_t
{
    UNDETERMINED = 0x0F,
    OFF = 0x33,
    STANDBY = 0x3C,
    PREPARING = 0x55,
    PRIMING = 0x5A,
    WAITING = 0x66,
    READY = 0x96
};

/// Where a bolus comes from, as told by the sender (IDS 4.6.2.18.3). Never use it for a safety decision.
enum class BolusActivationType : uint8_t
{
    UNDETERMINED = 0x0F,
    MANUAL = 0x33,
    RECOMMENDED = 0x3C,
    RECOMMENDED_CHANGED = 0x55,
    COMMANDED = 0x5A ///< Without user interaction, by an automated system
};

/**
 * @brief Pump annunciation/alarm types reported by the pump core and power subsystem.
 */
enum class AnnunciationType : uint16_t
{
    SYSTEM_ISSUE = 0x000F,
    MECHANICAL_ISSUE = 0x0033,
    OCCLUSION_DETECTED = 0x003C,
    RESERVOIR_ISSUE = 0x0055,
    RESERVOIR_EMPTY = 0x005A,
    RESERVOIR_LOW = 0x0066,
    PRIMING_ISSUE = 0x0069,
    INFUSION_SET_INCOMPLETE = 0x0096,
    INFUSION_SET_DETACHED = 0x0099,
    POWER_SOURCE_INSUFFICIENT = 0x00A5,
    BATTERY_EMPTY = 0x00AA,
    BATTERY_LOW = 0x00C3,
    BATTERY_MEDIUM = 0x00CC,
    BATTERY_FULL = 0x00F0,
    TEMPERATURE_OUT_OF_RANGE = 0x00FF,
    AIR_PRESSURE_OUT_OF_RANGE = 0x0303,
    BOLUS_CANCELED = 0x030C,
    TBR_OVER = 0x0330,
    TBR_CANCELED = 0x033F,
    MAX_DELIVERY = 0x0356,
    DATE_TIME_ISSUE = 0x0359,
    TEMPERATURE = 0x0365
    // MANUFACTURER_RESERVED_RANGE_START = 0xF000,
    // MANUFACTURER_RESERVED_RANGE_END = 0xFFF0
};

#endif // PUMP_TYPES_H
