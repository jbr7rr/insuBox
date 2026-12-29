#ifndef HMI_ALARM_POLICY_H
#define HMI_ALARM_POLICY_H

#include <cstdint>
#include <pump/AnnunciationPolicy.h>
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
        const uint8_t priority = annunciation_policy::priority(type);
        const bool clears = annunciation_policy::clearsOnAcknowledge(type);
        switch (type)
        {
        case AnnunciationType::OCCLUSION_DETECTED:
            return {type, AlarmSeverity::CRITICAL, priority, "Occlusion", "Check tubing & site", clears};
        case AnnunciationType::MECHANICAL_ISSUE:
            return {type, AlarmSeverity::CRITICAL, priority, "Motor Fault", "Check plunger & drive", clears};
        case AnnunciationType::SYSTEM_ISSUE:
            return {type, AlarmSeverity::CRITICAL, priority, "System Fault", "Check Alerts menu", clears};
        case AnnunciationType::RESERVOIR_EMPTY:
            return {type, AlarmSeverity::CRITICAL, priority, "Reservoir Empty", "Replace reservoir", clears};
        case AnnunciationType::BATTERY_EMPTY:
            return {type, AlarmSeverity::CRITICAL, priority, "Battery Empty", "Charge immediately", clears};
        case AnnunciationType::RESERVOIR_ISSUE:
            return {type, AlarmSeverity::CRITICAL, priority, "Reservoir Issue", "Reattach reservoir", clears};
        case AnnunciationType::INFUSION_SET_DETACHED:
            return {type, AlarmSeverity::CRITICAL, priority, "Set Detached", "Check infusion set", clears};
        case AnnunciationType::INFUSION_SET_INCOMPLETE:
            return {type, AlarmSeverity::WARNING, priority, "Set Incomplete", "Complete prime flow", clears};
        case AnnunciationType::PRIMING_ISSUE:
            return {type, AlarmSeverity::WARNING, priority, "Prime Issue", "Retry priming", clears};
        case AnnunciationType::DATE_TIME_ISSUE:
            return {type, AlarmSeverity::WARNING, priority, "Check Clock", "Menu > Alerts", clears};
        case AnnunciationType::MAX_DELIVERY:
            return {type, AlarmSeverity::WARNING, priority, "Max Delivery", "Hourly limit reached", clears};
        case AnnunciationType::RESERVOIR_LOW:
            return {type, AlarmSeverity::WARNING, priority, "Reservoir Low", "Prepare new cartridge", clears};
        case AnnunciationType::BATTERY_LOW:
            return {type, AlarmSeverity::WARNING, priority, "Battery Low", "Charge pump soon", clears};
        case AnnunciationType::POWER_SOURCE_INSUFFICIENT:
            return {type, AlarmSeverity::WARNING, priority, "Power Low", "Check charger", clears};
        case AnnunciationType::TEMPERATURE_OUT_OF_RANGE:
        case AnnunciationType::TEMPERATURE:
            return {type, AlarmSeverity::WARNING, priority, "Temp Range", "Move to room temp", clears};
        case AnnunciationType::AIR_PRESSURE_OUT_OF_RANGE:
            return {type, AlarmSeverity::WARNING, priority, "Pressure Alert", "Check altitude/site", clears};
        case AnnunciationType::BOLUS_CANCELED:
            return {type, AlarmSeverity::INFO, priority, "Bolus Canceled", "Check delivered dose", clears};
        case AnnunciationType::TBR_CANCELED:
            return {type, AlarmSeverity::INFO, priority, "TBR Canceled", "Scheduled basal active", clears};
        case AnnunciationType::TBR_OVER:
            return {type, AlarmSeverity::INFO, priority, "TBR Ended", "Scheduled basal active", clears};
        case AnnunciationType::BATTERY_MEDIUM:
            return {type, AlarmSeverity::INFO, priority, "Battery Medium", "Charge when convenient", clears};
        case AnnunciationType::BATTERY_FULL:
            return {type, AlarmSeverity::INFO, priority, "Battery Full", "Unplug USB to bolus", clears};
        default:
            return {type, AlarmSeverity::WARNING, priority, "Pump Alert", "Check pump status", clears};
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
            return {"Clock Jump", "Ack in Alerts menu"};
        case SafetyRejectReason::TIME_ZONE_NOT_SET:
            return {"No Time Zone", "Set in Alerts menu"};
        case SafetyRejectReason::THERAPY_STOPPED:
            return {"Therapy Stopped", "Resume in Therapy menu"};
        case SafetyRejectReason::FAULT_LOCKOUT:
            return {"Fault Lockout", "Reset in Alerts menu"};
        case SafetyRejectReason::RESERVOIR_DETACHED:
            return {"No Reservoir", "Attach cartridge first"};
        case SafetyRejectReason::NOT_PRIMED:
            return {"Not Primed", "Prime pump first"};
        case SafetyRejectReason::INSUFFICIENT_RESERVOIR:
            return {"Low Reservoir", "Not enough insulin"};
        case SafetyRejectReason::REQUEST_TOO_OLD:
            return {"Bolus Canceled", "Took too long to start"};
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
