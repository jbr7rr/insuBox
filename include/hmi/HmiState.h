#ifndef HMI_STATE_H
#define HMI_STATE_H

#include <array>
#include <cstdint>
#include <hmi/AlarmPolicy.h>
#include <optional>
#include <power/PowerServiceMessages.h>
#include <pump/ActiveAnnunciations.h>
#include <pump/PumpServiceMessages.h>

/**
 * @brief Automated Insulin Delivery (AID) display mode (Phase 4 slot).
 */
enum class AidMode : uint8_t
{
    NONE = 0U, ///< Open-loop only (no CGM/AID active).
    OPEN_LOOP, ///< CGM connected, loop in open/monitoring mode.
    AUTO,      ///< Closed-loop automated insulin delivery active.
    SUSPENDED  ///< AID low-glucose suspend active.
};

/**
 * @brief CGM glucose trend arrow direction (Phase 4 slot).
 */
enum class BgTrend : uint8_t
{
    UNKNOWN = 0U,
    DOUBLE_DOWN,
    DOWN,
    SLIGHT_DOWN,
    FLAT,
    SLIGHT_UP,
    UP,
    DOUBLE_UP
};

/**
 * @brief Phase 4 CGM/AID display view-model rendered on the main screen when active.
 */
struct AidDisplayState
{
    static constexpr size_t MAX_BG_HISTORY_POINTS = 24U; ///< Up to 2 hours at 5-minute CGM intervals.

    AidMode mode{AidMode::NONE};
    bool sensorPaired{false}; ///< True when a CGM sensor is active (renders BG + graph even in open-loop).
    bool cgmValid{false};
    float bgMmolL{0.0f};
    BgTrend trend{BgTrend::UNKNOWN};
    uint16_t bgAgeMinutes{0U};
    std::optional<float> iobUnits{}; ///< Current IOB in units, including open loop. Empty if unavailable or stale.
    std::array<uint16_t, MAX_BG_HISTORY_POINTS> bgHistoryDeciMmol{}; ///< Recent BG in 0.1 mmol/L units.
    uint8_t bgHistoryCount{0U};
};

/**
 * @brief Summary of the most recently stopped/partially-delivered user bolus.
 */
struct CanceledBolusSummary
{
    float requestedUnits{0.0f};
    float deliveredUnits{0.0f};
    uint32_t sequence{0U};
};

/**
 * @brief Coherent, thread-safe HMI view-model snapshot pushed from `HmiService` to `IHmiDevice`.
 */
struct HmiState
{
    bool hasPumpState{false};
    PumpTherapySnapshot pump{};

    bool hasBatteryState{false};
    BatteryStatus battery{};

    bool hasBolusProgress{false};
    BolusProgressUpdate bolusProgress{};

    bool hasLastBolus{false};
    float lastBolusUnits{0.0f};
    time_t lastBolusTimestamp{0};

    CanceledBolusSummary lastCanceledBolus{};

    bool btConnected{false};

    SafetyRejectionEvent lastRejection{};
    uint32_t rejectionSequence{0U};

    CalibrationResult lastCalibrationResult{CalibrationResult::NOT_READY};
    bool lastCalibrationPlungerRetracted{false}; ///< From the same CalibrationFinished event.
    uint32_t calibrationResultSequence{0U};      ///< Changes with every `CalibrationFinished`.

    bool updateModeSupported{true};
    bool updateModeActive{false};
    bool updateModeRejected{false};
    uint32_t updateModeSequence{0U};

    bool hmiChimesMuted{false};
    uint16_t displayTimeoutSec{30U};

    AidDisplayState aid{};

    /**
     * @brief Check whether a given annunciation is currently active.
     *
     * @param type Annunciation type to search for.
     * @return True if active, false otherwise.
     */
    bool hasAnnunciation(AnnunciationType type) const
    {
        return pump.annunciations.hasAnnunciation(type);
    }

    /**
     * @brief Check whether an active annunciation has been acknowledged.
     *
     * @param type Annunciation type to query.
     * @return True if active and acknowledged, false otherwise.
     */
    bool isAnnunciationAcknowledged(AnnunciationType type) const
    {
        return pump.annunciations.isAnnunciationAcknowledged(type);
    }

    /**
     * @brief Count how many active annunciations are not yet acknowledged.
     *
     * @return Number of unacknowledged active annunciations.
     */
    uint8_t unacknowledgedAlarmCount() const
    {
        return pump.annunciations.unacknowledgedAlarmCount();
    }

    /**
     * @brief Return metadata for the highest-priority unacknowledged active annunciation.
     *
     * @return Highest-priority unacknowledged alarm metadata, or `std::nullopt` if none.
     */
    std::optional<AlarmMetadata> highestUnacknowledgedAlarm() const
    {
        const auto index = pump.annunciations.highestUnacknowledgedIndex();
        if (!index.has_value())
        {
            return std::nullopt;
        }
        return hmi_policy::getAlarmMetadata(pump.annunciations.activeAnnunciations[*index]);
    }

    /**
     * @brief Return metadata for the highest-priority active annunciation (acknowledged or not).
     *
     * @return Highest-priority active alarm metadata, or `std::nullopt` if none.
     */
    std::optional<AlarmMetadata> highestActiveAlarm() const
    {
        std::optional<AlarmMetadata> best{};
        for (uint8_t i = 0U; i < pump.annunciations.activeAnnunciationCount; ++i)
        {
            const AlarmMetadata meta = hmi_policy::getAlarmMetadata(pump.annunciations.activeAnnunciations[i]);
            if (!best.has_value() || meta.priority > best->priority)
            {
                best = meta;
            }
        }
        return best;
    }

    /**
     * @brief Check whether starting a new bolus is currently blocked by the pump's safety checks or any active CRITICAL
     * alarm.
     *
     * @return True if bolus initiation must be prevented, false if eligible.
     */
    bool isBolusBlocked() const
    {
        if (!hasPumpState || !pump.deliveryReady)
        {
            return true;
        }
        const auto top = highestActiveAlarm();
        return top.has_value() && top->severity == AlarmSeverity::CRITICAL;
    }

    /**
     * @brief Check whether the plunger is moving for a task that the main screen offers to stop.
     *
     * @return True while a bolus, prime, retract, or calibration runs, false otherwise.
     */
    bool isStoppableMotion() const
    {
        const PumpActiveMode mode = pump.activeMode;
        return mode == PumpActiveMode::DELIVERING_BOLUS || mode == PumpActiveMode::PRIMING ||
               mode == PumpActiveMode::RETRACTING || mode == PumpActiveMode::CALIBRATING;
    }
};

#endif // HMI_STATE_H
