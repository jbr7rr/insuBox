#ifndef HMI_ALARM_POLICY_H
#define HMI_ALARM_POLICY_H

#include <cstdint>
#include <pump/AnnunciationPolicy.h>
#include <pump/PumpServiceMessages.h>

/**
 * @brief Severity tier for pump annunciations displayed on the HMI.
 */
using AlarmSeverity = AnnunciationSeverity;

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
};

/**
 * @brief Display metadata for a `SafetyRejectionEvent`.
 */
struct RejectionMessage
{
    const char *title{"Delivery Blocked"};
    const char *detail{"Check pump status"};
};

/**
 * @brief Display metadata for a `CalibrationFinished` result notice.
 */
struct CalibrationResultMessage
{
    AlarmSeverity severity{AlarmSeverity::WARNING};
    const char *title{"Calibration"};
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
        const AlarmSeverity severity = annunciation_policy::severity(type);
        const uint8_t priority = annunciation_policy::priority(type);
        switch (type)
        {
        case AnnunciationType::OCCLUSION_DETECTED:
            return {type, severity, priority, "Occlusion", "Check tubing & site"};
        case AnnunciationType::MAGNETIC_FAULT:
            return {type, severity, priority, "Magnetic Fault", "Move away from magnet"};
        case AnnunciationType::MECHANICAL_ISSUE:
            return {type, severity, priority, "Motor Fault", "Check plunger & drive"};
        case AnnunciationType::SYSTEM_ISSUE:
            return {type, severity, priority, "System Fault", "Check Alerts menu"};
        case AnnunciationType::RESERVOIR_EMPTY:
            return {type, severity, priority, "Reservoir Empty", "Replace reservoir"};
        case AnnunciationType::BATTERY_EMPTY:
            return {type, severity, priority, "Battery Empty", "Charge immediately"};
        case AnnunciationType::RESERVOIR_ISSUE:
            return {type, severity, priority, "Reservoir Issue", "Reattach reservoir"};
        case AnnunciationType::INFUSION_SET_DETACHED:
            return {type, severity, priority, "Set Detached", "Check infusion set"};
        case AnnunciationType::MAGNETIC_INTERFERENCE:
            return {type, severity, priority, "Magnetic Interference", "Move away from magnet"};
        case AnnunciationType::INFUSION_SET_INCOMPLETE:
            return {type, severity, priority, "Set Incomplete", "Complete prime flow"};
        case AnnunciationType::PRIMING_ISSUE:
            return {type, severity, priority, "Prime Issue", "Retry priming"};
        case AnnunciationType::DATE_TIME_ISSUE:
            return {type, severity, priority, "Check Clock", "Menu > Alerts"};
        case AnnunciationType::MAX_DELIVERY:
            return {type, severity, priority, "Max Delivery", "Hourly limit reached"};
        case AnnunciationType::RESERVOIR_LOW:
            return {type, severity, priority, "Reservoir Low", "Prepare new cartridge"};
        case AnnunciationType::BATTERY_LOW:
            return {type, severity, priority, "Battery Low", "Charge pump soon"};
        case AnnunciationType::POWER_SOURCE_INSUFFICIENT:
            return {type, severity, priority, "Power Low", "Check charger"};
        case AnnunciationType::TEMPERATURE_OUT_OF_RANGE:
        case AnnunciationType::TEMPERATURE:
            return {type, severity, priority, "Temp Range", "Move to room temp"};
        case AnnunciationType::AIR_PRESSURE_OUT_OF_RANGE:
            return {type, severity, priority, "Pressure Alert", "Check altitude/site"};
        case AnnunciationType::BOLUS_CANCELED:
            return {type, severity, priority, "Bolus Canceled", "Check delivered dose"};
        case AnnunciationType::TBR_CANCELED:
            return {type, severity, priority, "TBR Canceled", "Scheduled basal active"};
        case AnnunciationType::TBR_OVER:
            return {type, severity, priority, "TBR Ended", "Scheduled basal active"};
        case AnnunciationType::BATTERY_MEDIUM:
            return {type, severity, priority, "Battery Medium", "Charge when convenient"};
        case AnnunciationType::BATTERY_FULL:
            return {type, severity, priority, "Battery Full", "Unplug USB to bolus"};
        default:
            return {type, severity, priority, "Pump Alert", "Check pump status"};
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
            return {"Not Calibrated", "Reservoir > Calibrate"};
        case SafetyRejectReason::NOT_RETRACTED:
            return {"Retract First", "Retract, then calibrate"};
        case SafetyRejectReason::CLOCK_JUMP:
            return {"Clock Jump", "Ack in Alerts menu"};
        case SafetyRejectReason::TIME_ZONE_NOT_SET:
            return {"No Time Zone", "Set in Alerts menu"};
        case SafetyRejectReason::THERAPY_STOPPED:
            return {"Therapy Stopped", "Resume in Therapy menu"};
        case SafetyRejectReason::FAULT_LOCKOUT:
            return {"Fault Lockout", "Reset in Alerts menu"};
        case SafetyRejectReason::MAGNETIC_INTERFERENCE:
            return {"Magnetic Field", "Move away from magnet"};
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

    /**
     * @brief Map a calibration result to severity, title, and next-step text.
     *
     * @param result Outcome from `CalibrationFinished`.
     * @param plungerRetracted `CalibrationFinished::plungerRetracted`. The reservoir is only mentioned when true.
     * @return Concise notice suitable for the 284x76 display.
     */
    constexpr CalibrationResultMessage getCalibrationResultMessage(CalibrationResult result, bool plungerRetracted)
    {
        switch (result)
        {
        case CalibrationResult::PASSED:
            return plungerRetracted
                       ? CalibrationResultMessage{AlarmSeverity::INFO, "Calibration OK", "Insert reservoir, then prime"}
                       : CalibrationResultMessage{AlarmSeverity::WARNING, "Calibration OK",
                                                  "Retract, then insert reservoir"};
        case CalibrationResult::ABORTED:
            return {AlarmSeverity::WARNING, "Calib. Stopped", "Previous state kept"};
        case CalibrationResult::NOT_READY:
            return {AlarmSeverity::WARNING, "Retract First", "Retract, then calibrate"};
        case CalibrationResult::SENSOR_ERROR:
            return {AlarmSeverity::WARNING, "Sensor Error", "Calibration cleared, retry"};
        case CalibrationResult::STALLED:
            return {AlarmSeverity::WARNING, "Plunger Stalled", "Check drive, then retry"};
        case CalibrationResult::SELF_TEST_FAILED:
            return {AlarmSeverity::WARNING, "Self-Test Failed", "Calibration cleared, retry"};
        case CalibrationResult::STORAGE_FAULT:
            return {AlarmSeverity::WARNING, "Storage Fault", "Calibration blocked, retry"};
        case CalibrationResult::MOTOR_FAULT:
        default:
            return {AlarmSeverity::WARNING, "Motor Fault", "Check drive, then retract"};
        }
    }
} // namespace hmi_policy

#endif // HMI_ALARM_POLICY_H
