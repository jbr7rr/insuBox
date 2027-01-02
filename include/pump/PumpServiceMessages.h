#ifndef PUMP_SERVICE_MESSAGES_H
#define PUMP_SERVICE_MESSAGES_H

#include <control/IdsEnums.h>
#include <ctime>
#include <optional>
#include <pump/ActiveAnnunciations.h>
#include <pump/HistoryTypes.h>
#include <pump/SafetyTypes.h>
#include <pump/TimeZoneSetting.h>
#include <zephyr/types.h>

struct PumpAnnunciationStatus
{
    AnnunciationType annunciation;
    bool cancel;
};

struct AnnunciationIdBaseUpdated
{
    uint16_t firstId{0U};
};

enum class RequestSource : uint8_t
{
    OTHER = 0U, ///< Shell and tests
    PUMP_SCREEN,
    PHONE
};

/// Chosen by the sender, so it can recognise the answer.
struct RequestId
{
    RequestSource source{RequestSource::OTHER};
    uint16_t number{0U};
};

enum class RequestKind : uint8_t
{
    BOLUS = 0U,
    CANCEL_BOLUS,
    TEMP_BASAL,
    CANCEL_TEMP_BASAL,
    STOP_THERAPY,
    RESUME_THERAPY,
    BASAL_PROFILE,
    ALARM_ACK,
    ALARM_SNOOZE,
    BASAL_TEMPLATE_ACTIVATE,
    BASAL_TEMPLATE_RESET
};

/// Every request that has a `RequestId` gets exactly one answer.
struct RequestAnswer
{
    RequestId request{};
    RequestKind kind{RequestKind::BOLUS};
    bool accepted{false};
    SafetyRejectReason reason{SafetyRejectReason::NONE}; ///< Why it was refused.
    uint16_t bolusId{0U};                                ///< Only for a bolus. 0 is never a bolus.
};

struct BolusRequest
{
    float amount;
    time_t timestamp;
    RequestId request{};
    BolusActivationType activationType{BolusActivationType::UNDETERMINED};
};

/// Stop one bolus. Has no effect on any other delivery, also if this bolus has just finished.
struct CancelBolus
{
    uint16_t bolusId{0U};
    RequestId request{};
};

/// Stop all insulin until the user resumes. Also ends a temporary basal rate.
struct StopTherapy
{
    RequestId request{};
};

struct ResumeTherapy
{
    RequestId request{};
};

struct StopBolus
{
};

struct RetractRequest
{
};

struct PrimeRequest
{
};

struct CalibrateRequest
{
};

/// Result of a Hall position sensor calibration sweep.
enum class CalibrationOutcome : uint8_t
{
    NONE = 0U,             ///< Still in progress or not yet run.
    PASSED,                ///< Sweep, self-test, NVS save, and return retract succeeded.
    PASSED_RETRACT_NEEDED, ///< Sweep and NVS save succeeded, but return retract did not finish; retract before loading.
    FAILED,                ///< Invalidation failed, sweep stalled, sensor read failed, or self-test failed.
    ABORTED                ///< Operator stopped calibration sweep before completion.
};

struct CalibrationProgressUpdate
{
    uint8_t percent{0U}; ///< Sweep completion percentage (0..100).
    bool completed{false};
    CalibrationOutcome outcome{CalibrationOutcome::NONE};
};

struct BolusProgressUpdate
{
    float requestedAmount{0.0f};
    time_t requestedTimestamp{0};
    float deliveredAmount{0.0f};
    time_t deliveredTimestamp{0};
    bool completed{false};
    DeliveryKind kind{DeliveryKind::BOLUS};
    uint16_t bolusId{0U}; ///< 0 for a basal dose.
};

/// What to do with a temp basal that is already running.
enum class TempBasalStart : uint8_t
{
    ANY = 0U,   ///< Replace it if there is one.
    NEW_ONLY,   ///< Refuse if one is running.
    CHANGE_ONLY ///< Refuse if none is running.
};

struct TempBasalRequest
{
    float rateUph{0.0f};
    uint16_t durationMinutes{0U};
    time_t timestamp{0};
    RequestId request{};
    TempBasalStart start{TempBasalStart::ANY};
};

struct CancelTempBasal
{
    RequestId request{};
};

struct ClockJumpAcknowledge
{
};

/// Set the UTC clock, from the pump's screen or the phone. A jump still has to be acknowledged.
struct SetClock
{
    time_t time{0};
};

/// Sent by PumpService when the clock, time zone, or DST offset changes.
struct CurrentTimeChanged
{
    uint8_t adjustReason{0U};
};

/// The user chose a time zone on the pump. This also answers a waiting time zone from the phone.
struct SetTimeZone
{
    TimeZoneSetting setting{};
};

/// The phone told which time zone it is in.
struct PhoneTimeZoneReport
{
    PhoneTimeZone zone{};
};

/// The user keeps the pump's time zone instead of the phone's.
struct RefusePhoneTimeZone
{
};

/// Choose whether a new time zone from the phone needs confirmation on the pump.
struct SetConfirmPhoneTimeZone
{
    bool confirm{true};
};

enum class AudioTone : uint8_t
{
    NONE = 0U,
    CRITICAL_ALARM, ///< High-priority repeating Class C alarm tone
    WARNING_ALARM,  ///< Low/warning-priority alert tone
    HMI_WELCOME,    ///< Non-critical HMI startup chime
    HMI_KEY_CLICK,  ///< Non-critical HMI encoder click
    HMI_CONFIRM,    ///< Non-critical HMI confirmation/notice chime
    HMI_SUCCESS     ///< Non-critical HMI success chime
};

struct HmiAudioRequest
{
    AudioTone tone{AudioTone::HMI_KEY_CLICK};
};

struct AlarmAcknowledge
{
    AnnunciationType annunciation{AnnunciationType::SYSTEM_ISSUE};
    RequestId request{};
};

/// Silence an alarm for a short time. Unlike `AlarmAcknowledge`, it stays open on the pump screen.
struct AlarmSnooze
{
    AnnunciationType annunciation{AnnunciationType::SYSTEM_ISSUE};
    RequestId request{};
};

struct ClearOcclusionFault
{
};

struct ClearHardwareFault
{
};

struct ClearMagneticFault
{
};

struct PumpFaultEvent
{
    AnnunciationType fault{AnnunciationType::OCCLUSION_DETECTED};
};

struct StorageFaultReset
{
};

struct BasalProfileUpdate
{
    BasalProfile profile{};
    RequestId request{};
    uint8_t templateNumber{0U};    ///< `1..COUNT`, or 0 to select the active template when the command executes.
    uint32_t expectedRevision{0U}; ///< Non-zero rejects the edit if the template store changed since the draft opened.
};

/// Clear the active basal profile template selection while therapy is stopped.
struct ClearActiveBasalTemplate
{
};

struct BasalTemplateActivate
{
    uint8_t templateNumber{0U};
    RequestId request{};
    uint32_t expectedRevision{0U}; ///< 0 disables the revision check.
};

struct BasalTemplateReset
{
    uint8_t templateMask{0U}; ///< Bit `(templateNumber - 1)` for each configured, non-active template to reset.
    RequestId request{};
    uint32_t expectedRevision{0U}; ///< 0 disables the revision check.
};

struct BasalTemplateRead
{
    uint8_t templateNumber{0U};
    RequestId request{};
};

struct BasalTemplateView
{
    RequestId request{};
    uint8_t templateNumber{0U};
    bool accepted{false};
    SafetyRejectReason reason{SafetyRejectReason::NONE};
    uint32_t revision{0U};
    BasalProfile profile{};
};

struct SafetyLimitsUpdate
{
    SafetyLimits limits{};
};

struct UsbConnectionStateChanged
{
    bool connected{false};
};

struct SafetyRejectionEvent
{
    SafetyRejectReason reason{SafetyRejectReason::NONE};
    float requestedUnits{0.0f};
};

struct RequestPumpState
{
};

/// The bolus that is running.
struct ActiveBolus
{
    float units{0.0f}; ///< Requested amount.
    RequestSource source{RequestSource::OTHER};
    BolusActivationType activationType{BolusActivationType::UNDETERMINED};
};

struct PumpTherapySnapshot
{
    PumpActiveMode activeMode{PumpActiveMode::IDLE};
    TherapyControlState therapyControlState{TherapyControlState::UNDETERMINED};
    OperationalState operationalState{OperationalState::UNDETERMINED};
    bool reservoirAttached{false};
    bool reservoirLevelKnown{false};
    float reservoirLevelUnits{0.0f};
    bool primed{false};
    bool calibrated{false};
    bool plungerRetracted{false};
    bool usbConnected{false};
    bool deliveryReady{false}; ///< False while the safety checks refuse every delivery.
    bool clockJumpLatched{false};
    bool faultLockout{false};
    bool therapyStopped{false};     ///< The user stopped the therapy.
    bool therapyStopUnsaved{false}; ///< The stop is not in storage yet, a restart would lose it.
    uint16_t activeBolusId{0U};     ///< 0 while no bolus is running.
    uint16_t lastBolusId{0U};       ///< Last bolus that started since boot, also when it is finished.
    ActiveBolus activeBolus{};      ///< Only valid while `activeBolusId` is not 0.
    uint8_t faultLockoutMask{FaultLockoutFlags::NONE};
    float scheduledBasalRateUph{0.0f};
    float effectiveBasalRateUph{0.0f};
    float deliveredLastHourUnits{0.0f};
    TempBasalRate activeTbr{};
    float totalDailyBasalUnits{0.0f};        ///< Total daily basal of the active template, or 0 when none is active.
    uint8_t activeBasalTemplate{1U};         ///< Active 1-based template number.
    uint8_t configuredBasalTemplates{0x01U}; ///< Bit `(templateNumber - 1)` for each configured slot.
    uint32_t basalTemplateRevision{0U};      ///< Changes with every accepted template mutation, including RAM clamps.
    SafetyLimits safetyLimits{};
    TimeZoneSetting timeZone{};
    std::optional<PhoneTimeZone> waitingPhoneZone{}; ///< Set while the user has to accept or refuse it.
    uint32_t phoneZoneChanges{0U};                   ///< Counts changes by the phone since boot, for a notice.
    uint32_t phoneProfileChanges{0U};                ///< Counts basal profiles from the phone since boot.
    InsulinTotals today{};                           ///< Since local midnight.
    InsulinTotals delivered{};                       ///< Lifetime counters.
    bool todayValid{false};                          ///< False if insulin given today can be missing from `today`.
    bool deliveredValid{false};                      ///< False if the lifetime counters could not be read.
    uint32_t nextHistorySequence{0U};                ///< Changes with every entry in the pump history.
    uint32_t snapshotSequence{0U};                   ///< Monotonic publish sequence (0 in synthetic unit tests).
    ActiveAnnunciations annunciations{};             ///< Authoritative active/acknowledged/snoozed annunciations.
    time_t timestamp{0};
};

#endif // PUMP_SERVICE_MESSAGES_H
