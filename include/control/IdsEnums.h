#ifndef IDS_ENUMS_H
#define IDS_ENUMS_H

#include <cstdint>
#include <zephyr/sys/util_macro.h>

enum class TherapyControlState : uint8_t
{
    UNDETERMINED = 0X0F,
    STOP = 0x33,
    PAUSE = 0x3C,
    RUN = 0x55
};

enum class OperationalState : uint8_t
{
    UNDETERMINED = 0X0F,
    OFF = 0x33,
    STANDBY = 0x3C,
    PREPARING = 0x55,
    PRIMING = 0X5A,
    WAITING = 0x66,
    READY = 0x96
};

enum class IddFeatureFlags : uint32_t
{
    BASAL_RATE = BIT(1),
    TBR_ABSOLUTE = BIT(2)
};

enum class StatusReaderOpCode : uint16_t
{
    RESPONSE_CODE = 0x0303,
    RESET_STATUS = 0x030C,
    GET_ACTIVE_BOLUS_IDS = 0x0330,
    GET_ACTIVE_BOLUS_IDS_RESPONSE = 0x033F,
    GET_ACTIVE_BASAL_RATE = 0x0365,
    GET_ACTIVE_BASAL_RATE_RESPONSE = 0x036A,
    GET_TOTAL_DAILY_INSULIN = 0x0395,
    GET_TOTAL_DAILY_INSULIN_RESPONSE = 0x039A,
    GET_DELIVERED_INSULIN = 0x03C0,
    GET_DELIVERED_INSULIN_RESPONSE = 0x03CF
};

enum class StatusReaderResponse : uint8_t
{
    SUCCESS = 0x0F,
    OP_CODE_NOT_SUPPORTED = 0x70,
    INVALID_OPERAND = 0x71,
    PROCEDURE_NOT_COMPLETED = 0x72,
    PROCEDURE_NOT_APPLICABLE = 0x74
};

enum class TbrType : uint8_t
{
    ABSOLUTE = 0x33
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

enum class StatusChangedFlags : uint8_t
{
    THERAPY_CONTROL_STATE_CHANGED = BIT(0),
    OPERATIONAL_STATE_CHANGED = BIT(1),
    RESERVOIR_CHANGED = BIT(2),
    ANNUNCIATION_CHANGED = BIT(3),
    TOTAL_DAILY_INSULIN_CHANGED = BIT(4),
    ACTIVE_BASAL_RATE_CHANGED = BIT(5),
    ACTIVE_BOLUS_CHANGED = BIT(6),
    HISTORY_EVENT_RECORDED = BIT(7)
};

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

enum class AnnunciationStatus : uint8_t
{
    UNDETERMINED = 0x0F,
    PENDING = 0x33,
    SNOOZED = 0x3C,
    CONFIRMED = 0x55
};

#endif // IDS_ENUMS_H