#ifndef HMI_STATE_H
#define HMI_STATE_H

#include <array>
#include <cstdint>
#include <hmi/AlarmPolicy.h>
#include <optional>
#include <power/PowerServiceMessages.h>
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
    static constexpr size_t MAX_ACTIVE_ANNUNCIATIONS = 8U;

    bool hasPumpState{false};
    bool hasTherapySnapshot{false};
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

    std::array<AnnunciationType, MAX_ACTIVE_ANNUNCIATIONS> activeAnnunciations{};
    std::array<bool, MAX_ACTIVE_ANNUNCIATIONS> annunciationAcknowledged{};
    uint8_t activeAnnunciationCount{0U};
    bool systemIssueFromUsb{false};

    SafetyRejectionEvent lastRejection{};
    uint32_t rejectionSequence{0U};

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
        for (uint8_t i = 0U; i < activeAnnunciationCount; ++i)
        {
            if (activeAnnunciations[i] == type)
            {
                return true;
            }
        }
        return false;
    }

    /**
     * @brief Check whether an active annunciation has been acknowledged on the HMI.
     *
     * @param type Annunciation type to query.
     * @return True if active and acknowledged, false otherwise.
     */
    bool isAnnunciationAcknowledged(AnnunciationType type) const
    {
        for (uint8_t i = 0U; i < activeAnnunciationCount; ++i)
        {
            if (activeAnnunciations[i] == type)
            {
                return annunciationAcknowledged[i];
            }
        }
        return false;
    }

    /**
     * @brief Acknowledge an active annunciation on the HMI (clearing one-shot notices, silencing persistent faults).
     *
     * @param type Annunciation type to acknowledge.
     * @return True if found and updated, false if not active.
     */
    bool acknowledgeAnnunciation(AnnunciationType type)
    {
        for (uint8_t i = 0U; i < activeAnnunciationCount; ++i)
        {
            if (activeAnnunciations[i] == type)
            {
                const bool clearNonLockoutSystemIssue = (type == AnnunciationType::SYSTEM_ISSUE) && hasPumpState &&
                                                        !pump.faultLockout && !pump.usbConnected;
                if (hmi_policy::getAlarmMetadata(type).clearOnAcknowledge || clearNonLockoutSystemIssue)
                {
                    updateAnnunciation(type, true);
                }
                else
                {
                    annunciationAcknowledged[i] = true;
                }
                return true;
            }
        }
        return false;
    }

    /**
     * @brief Count how many active annunciations are not yet acknowledged.
     *
     * @return Number of unacknowledged active annunciations.
     */
    uint8_t unacknowledgedAlarmCount() const
    {
        uint8_t count = 0U;
        for (uint8_t i = 0U; i < activeAnnunciationCount; ++i)
        {
            if (!annunciationAcknowledged[i])
            {
                ++count;
            }
        }
        return count;
    }

    /**
     * @brief Return metadata for the highest-priority unacknowledged active annunciation.
     *
     * @return Highest-priority unacknowledged alarm metadata, or `std::nullopt` if none.
     */
    std::optional<AlarmMetadata> highestUnacknowledgedAlarm() const
    {
        std::optional<AlarmMetadata> best{};
        for (uint8_t i = 0U; i < activeAnnunciationCount; ++i)
        {
            if (annunciationAcknowledged[i])
            {
                continue;
            }
            const AlarmMetadata meta = hmi_policy::getAlarmMetadata(activeAnnunciations[i]);
            if (!best.has_value() || meta.priority > best->priority)
            {
                best = meta;
            }
        }
        return best;
    }

    /**
     * @brief Return metadata for the highest-priority active annunciation (acknowledged or not).
     *
     * @return Highest-priority active alarm metadata, or `std::nullopt` if none.
     */
    std::optional<AlarmMetadata> highestActiveAlarm() const
    {
        std::optional<AlarmMetadata> best{};
        for (uint8_t i = 0U; i < activeAnnunciationCount; ++i)
        {
            const AlarmMetadata meta = hmi_policy::getAlarmMetadata(activeAnnunciations[i]);
            if (!best.has_value() || meta.priority > best->priority)
            {
                best = meta;
            }
        }
        return best;
    }

    /**
     * @brief Check whether starting a new bolus is currently blocked by pump lockouts or any active CRITICAL alarm.
     *
     * @return True if bolus initiation must be prevented, false if eligible.
     */
    bool isBolusBlocked() const
    {
        if (!hasPumpState || pump.faultLockout || pump.activeMode == PumpActiveMode::FAULT_LOCKOUT ||
            pump.clockJumpLatched || pump.usbConnected || !pump.primed)
        {
            return true;
        }
        const auto top = highestActiveAlarm();
        return top.has_value() && top->severity == AlarmSeverity::CRITICAL;
    }

    /**
     * @brief Clear condition-based annunciations whose underlying pump state has recovered.
     *
     * @details Retains `SYSTEM_ISSUE` while `pump.faultLockout` is true, and never clears
     * hardware/sensor faults without a matching recovery condition (e.g. `OCCLUSION_DETECTED`).
     */
    void reconcilePumpState()
    {
        if (!hasPumpState)
        {
            return;
        }
        const bool storageFault = (pump.faultLockoutMask & FaultLockoutFlags::STORAGE) != 0U ||
                                  (pump.faultLockout && pump.faultLockoutMask == FaultLockoutFlags::NONE);
        if (!storageFault && !pump.usbConnected &&
            (systemIssueFromUsb || isAnnunciationAcknowledged(AnnunciationType::SYSTEM_ISSUE)))
        {
            updateAnnunciation(AnnunciationType::SYSTEM_ISSUE, true);
        }
        if (pump.reservoirAttached)
        {
            updateAnnunciation(AnnunciationType::RESERVOIR_ISSUE, true);
        }
        const bool emptyLatched = (pump.faultLockoutMask & FaultLockoutFlags::RESERVOIR_EMPTY) != 0U;
        if (!emptyLatched && pump.reservoirLevelKnown && pump.reservoirLevelUnits > 0.0f)
        {
            updateAnnunciation(AnnunciationType::RESERVOIR_EMPTY, true);
        }
        if (!pump.clockJumpLatched)
        {
            updateAnnunciation(AnnunciationType::DATE_TIME_ISSUE, true);
        }
        if (pump.primed)
        {
            updateAnnunciation(AnnunciationType::PRIMING_ISSUE, true);
            updateAnnunciation(AnnunciationType::INFUSION_SET_INCOMPLETE, true);
        }
    }

    /**
     * @brief Record or clear an active annunciation in the fixed-size list.
     *
     * @param type Annunciation type.
     * @param cancel True to remove the annunciation, false to add it if not already present.
     */
    void updateAnnunciation(AnnunciationType type, bool cancel)
    {
        if (cancel)
        {
            if (type == AnnunciationType::SYSTEM_ISSUE)
            {
                systemIssueFromUsb = false;
            }
            for (uint8_t i = 0U; i < activeAnnunciationCount; ++i)
            {
                if (activeAnnunciations[i] == type)
                {
                    for (uint8_t j = i; j + 1U < activeAnnunciationCount; ++j)
                    {
                        activeAnnunciations[j] = activeAnnunciations[j + 1U];
                        annunciationAcknowledged[j] = annunciationAcknowledged[j + 1U];
                    }
                    --activeAnnunciationCount;
                    activeAnnunciations[activeAnnunciationCount] = AnnunciationType::SYSTEM_ISSUE;
                    annunciationAcknowledged[activeAnnunciationCount] = false;
                    return;
                }
            }
            return;
        }

        if (hasAnnunciation(type))
        {
            return;
        }
        if (activeAnnunciationCount < MAX_ACTIVE_ANNUNCIATIONS)
        {
            activeAnnunciations[activeAnnunciationCount] = type;
            annunciationAcknowledged[activeAnnunciationCount] = false;
            ++activeAnnunciationCount;
            if (type == AnnunciationType::SYSTEM_ISSUE)
            {
                systemIssueFromUsb = hasPumpState && pump.usbConnected && !pump.faultLockout;
            }
        }
    }
};

#endif // HMI_STATE_H
