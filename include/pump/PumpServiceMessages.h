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
    float requestedAmount;
    time_t requestedTimestamp;
    float deliveredAmount;
    time_t deliveredTimestamp;
    bool completed;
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

#endif // PUMP_SERVICE_MESSAGES_H
