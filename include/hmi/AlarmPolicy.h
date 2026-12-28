#ifndef HMI_ALARM_POLICY_H
#define HMI_ALARM_POLICY_H

#include <cstdint>
#include <pump/PumpServiceMessages.h>

/**
 * @brief Severity tier for pump annunciations displayed on the HMI.
 */
enum class AlarmSeverity : uint8_t
{
    INFO = 0U,
    WARNING,
    CRITICAL
};

/**
 * @brief Display metadata and priority for a pump annunciation.
 */
struct AlarmMetadata
{
    AnnunciationType type{AnnunciationType::SYSTEM_ISSUE};
    AlarmSeverity severity{AlarmSeverity::WARNING};
    uint8_t priority{0U}; ///< Higher value means higher display priority.
    const char *title{"Pump Alert"};
    const char *action{"Check pump status"};
    bool clearOnAcknowledge{false}; ///< True for one-shot/info notices that clear completely when acknowledged.
};

/**
 * @brief Display metadata for a `SafetyRejectionEvent`.
 */
struct RejectionMessage
{
    const char *title{"Delivery Blocked"};
    const char *detail{"Check pump status"};
};

namespace hmi_policy
{
    /**
     * @brief Look up severity, priority, title, and actionable text for an annunciation.
     *
     * @param type Pump annunciation type.
     * @return Display metadata for @p type.
     */
    constexpr AlarmMetadata getAlarmMetadata(AnnunciationType type)
    {
        switch (type)
        {
        case AnnunciationType::OCCLUSION_DETECTED:
            return {type, AlarmSeverity::CRITICAL, 100U, "Occlusion", "Check tubing & site"};
        case AnnunciationType::MECHANICAL_ISSUE:
            return {type, AlarmSeverity::CRITICAL, 95U, "Motor Fault", "Check plunger & drive"};
        case AnnunciationType::SYSTEM_ISSUE:
            return {type, AlarmSeverity::CRITICAL, 92U, "System Fault", "Check Alarms menu"};
        case AnnunciationType::RESERVOIR_EMPTY:
            return {type, AlarmSeverity::CRITICAL, 90U, "Reservoir Empty", "Replace reservoir"};
        case AnnunciationType::BATTERY_EMPTY:
            return {type, AlarmSeverity::CRITICAL, 88U, "Battery Empty", "Charge immediately"};
        case AnnunciationType::RESERVOIR_ISSUE:
            return {type, AlarmSeverity::CRITICAL, 85U, "Reservoir Issue", "Reattach reservoir"};
        case AnnunciationType::INFUSION_SET_DETACHED:
            return {type, AlarmSeverity::CRITICAL, 84U, "Set Detached", "Check infusion set"};
        case AnnunciationType::INFUSION_SET_INCOMPLETE:
            return {type, AlarmSeverity::WARNING, 70U, "Set Incomplete", "Complete prime flow"};
        case AnnunciationType::PRIMING_ISSUE:
            return {type, AlarmSeverity::WARNING, 68U, "Prime Issue", "Retry priming"};
        case AnnunciationType::DATE_TIME_ISSUE:
            return {type, AlarmSeverity::WARNING, 65U, "Clock Jump", "Ack in Alarms menu"};
        case AnnunciationType::MAX_DELIVERY:
            return {type, AlarmSeverity::WARNING, 60U, "Max Delivery", "Hourly limit reached", true};
        case AnnunciationType::RESERVOIR_LOW:
            return {type, AlarmSeverity::WARNING, 55U, "Reservoir Low", "Prepare new cartridge"};
        case AnnunciationType::BATTERY_LOW:
            return {type, AlarmSeverity::WARNING, 50U, "Battery Low", "Charge pump soon"};
        case AnnunciationType::POWER_SOURCE_INSUFFICIENT:
            return {type, AlarmSeverity::WARNING, 48U, "Power Low", "Check charger"};
        case AnnunciationType::TEMPERATURE_OUT_OF_RANGE:
        case AnnunciationType::TEMPERATURE:
            return {type, AlarmSeverity::WARNING, 45U, "Temp Range", "Move to room temp"};
        case AnnunciationType::AIR_PRESSURE_OUT_OF_RANGE:
            return {type, AlarmSeverity::WARNING, 42U, "Pressure Alert", "Check altitude/site"};
        case AnnunciationType::BOLUS_CANCELED:
            return {type, AlarmSeverity::INFO, 25U, "Bolus Canceled", "Check delivered dose", true};
        case AnnunciationType::TBR_CANCELED:
            return {type, AlarmSeverity::INFO, 20U, "TBR Canceled", "Scheduled basal active", true};
        case AnnunciationType::TBR_OVER:
            return {type, AlarmSeverity::INFO, 15U, "TBR Ended", "Scheduled basal active", true};
        case AnnunciationType::BATTERY_MEDIUM:
            return {type, AlarmSeverity::INFO, 10U, "Battery Medium", "Charge when convenient", true};
        case AnnunciationType::BATTERY_FULL:
            return {type, AlarmSeverity::INFO, 5U, "Battery Full", "Unplug USB to bolus", true};
        default:
            return {type, AlarmSeverity::WARNING, 40U, "Pump Alert", "Check pump status"};
        }
    }

    /**
     * @brief Map a `SafetyRejectReason` to user-friendly title and actionable detail text.
     *
     * @param reason Safety rejection reason from `PumpService`.
     * @return Concise title and detail suitable for the 284x76 display.
     */
    constexpr RejectionMessage getRejectionMessage(SafetyRejectReason reason)
    {
        switch (reason)
        {
        case SafetyRejectReason::USB_WEAR_INTERLOCK:
            return {"USB Connected", "Unplug USB to deliver"};
        case SafetyRejectReason::NOT_CALIBRATED:
            return {"Not Calibrated", "Retract to calibrate"};
        case SafetyRejectReason::CLOCK_JUMP:
            return {"Clock Jump", "Ack in Alarms menu"};
        case SafetyRejectReason::FAULT_LOCKOUT:
            return {"Fault Lockout", "Reset in Alarms menu"};
        case SafetyRejectReason::RESERVOIR_DETACHED:
            return {"No Reservoir", "Attach cartridge first"};
        case SafetyRejectReason::NOT_PRIMED:
            return {"Not Primed", "Prime pump first"};
        case SafetyRejectReason::INSUFFICIENT_RESERVOIR:
            return {"Low Reservoir", "Not enough insulin"};
        case SafetyRejectReason::PUMP_BUSY:
            return {"Pump Busy", "Wait for active task"};
        case SafetyRejectReason::EXCEEDS_MAX_SINGLE_BOLUS:
            return {"Over Bolus Cap", "Reduce bolus amount"};
        case SafetyRejectReason::EXCEEDS_MAX_BASAL_RATE:
            return {"Over Basal Cap", "Reduce basal rate"};
        case SafetyRejectReason::EXCEEDS_MAX_HOURLY_DELIVERY:
            return {"Hourly Cap Hit", "Exceeds 1h max limit"};
        case SafetyRejectReason::STORAGE_ERROR:
            return {"Storage Error", "Delivery blocked"};
        case SafetyRejectReason::INVALID_INPUT:
            return {"Invalid Dose", "Check entered value"};
        case SafetyRejectReason::NONE:
        default:
            return {"Delivery Blocked", "Check pump status"};
        }
    }
} // namespace hmi_policy

#endif // HMI_ALARM_POLICY_H
