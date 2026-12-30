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
    ALARM_SNOOZE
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

/// Start an explicit Hall position sensor calibration sweep. The plunger must be retracted.
struct CalibrateRequest
{
};

/// Outcome of an explicit Hall position sensor calibration sweep.
enum class CalibrationResult : uint8_t
{
    PASSED = 0U,      ///< The new LUT passed the self-test and is saved.
    ABORTED,          ///< Stopped by the user. The previous LUT, if there was one, is used again.
    NOT_READY,        ///< The plunger was not retracted or the device was busy. Nothing moved.
    SENSOR_ERROR,     ///< A sensor read or LUT store failed. Calibration is cleared.
    STALLED,          ///< The plunger stopped moving during the sweep. Calibration is cleared.
    SELF_TEST_FAILED, ///< The full LUT failed the self-test or was not saved. Calibration is cleared.
    MOTOR_FAULT,      ///< The motor or driver reported an error. Calibration is cleared.
    STORAGE_FAULT     ///< The saved LUT could not be deleted after a failure. It is blocked until a new pass.
};

/// Sent once when a calibration sweep ends, after the automatic retract (if any) is finished.
struct CalibrationFinished
{
    CalibrationResult result{CalibrationResult::NOT_READY};
    bool plungerRetracted{false}; ///< True only if the plunger is confirmed at the bottom stop at the end.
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
    bool plungerRetracted{false};      ///< True after a good retract until the plunger moves again.
    uint8_t calibrationProgressPct{0}; ///< Sweep progress, only valid while `activeMode` is `CALIBRATING`.
    bool usbConnected{false};
    bool magneticInterference{false};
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
    BasalProfile basalProfile{};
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
