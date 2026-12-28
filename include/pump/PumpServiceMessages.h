#ifndef PUMP_SERVICE_MESSAGES_H
#define PUMP_SERVICE_MESSAGES_H

#include <control/IdsEnums.h>
#include <ctime>
#include <optional>
#include <pump/SafetyTypes.h>
#include <utils/sfloat.h>
#include <zephyr/types.h>

struct PumpStatus
{
    std::optional<TherapyControlState> therapyControlState;
    std::optional<OperationalState> operationalState;
    std::optional<SFloat> reservoirLevel;
    std::optional<bool> reservoirAttached;
    std::optional<bool> primed;
    std::optional<bool> retractCompleted;
    std::optional<bool> calibrated;
};

struct PumpAnnunciationStatus
{
    AnnunciationType annunciation;
    bool cancel;
};

struct BolusRequest
{
    float amount;
    time_t timestamp;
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

struct BolusProgressUpdate
{
    float requestedAmount{0.0f};
    time_t requestedTimestamp{0};
    float deliveredAmount{0.0f};
    time_t deliveredTimestamp{0};
    bool completed{false};
    DeliveryKind kind{DeliveryKind::BOLUS};
};

struct TempBasalRequest
{
    float rateUph{0.0f};
    uint16_t durationMinutes{0U};
    time_t timestamp{0};
};

struct CancelTempBasal
{
};

struct ClockJumpAcknowledge
{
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
};

struct ClearOcclusionFault
{
};

struct ClearHardwareFault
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

struct PumpTherapySnapshot
{
    PumpActiveMode activeMode{PumpActiveMode::IDLE};
    bool reservoirAttached{false};
    bool reservoirLevelKnown{false};
    float reservoirLevelUnits{0.0f};
    bool primed{false};
    bool calibrated{false};
    bool usbConnected{false};
    bool deliveryReady{false}; ///< False while the safety checks refuse every delivery.
    bool clockJumpLatched{false};
    bool faultLockout{false};
    uint8_t faultLockoutMask{FaultLockoutFlags::NONE};
    float scheduledBasalRateUph{0.0f};
    float effectiveBasalRateUph{0.0f};
    float deliveredLastHourUnits{0.0f};
    TempBasalRate activeTbr{};
    BasalProfile basalProfile{};
    SafetyLimits safetyLimits{};
    time_t timestamp{0};
};

#endif // PUMP_SERVICE_MESSAGES_H
