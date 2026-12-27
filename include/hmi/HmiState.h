#ifndef HMI_STATE_H
#define HMI_STATE_H

#include <array>
#include <cstdint>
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
 * @brief Coherent, thread-safe HMI view-model snapshot pushed from `HmiService` to `IHmiDevice`.
 */
struct HmiState
{
    static constexpr size_t MAX_ACTIVE_ANNUNCIATIONS = 8U;

    bool hasPumpState{false};
    PumpTherapySnapshot pump{};

    bool hasBatteryState{false};
    BatteryStatus battery{};

    bool hasBolusProgress{false};
    BolusProgressUpdate bolusProgress{};

    bool hasLastBolus{false};
    float lastBolusUnits{0.0f};
    time_t lastBolusTimestamp{0};

    bool btConnected{false};

    std::array<AnnunciationType, MAX_ACTIVE_ANNUNCIATIONS> activeAnnunciations{};
    uint8_t activeAnnunciationCount{0U};

    SafetyRejectionEvent lastRejection{};
    uint32_t rejectionSequence{0U};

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
     * @brief Record or clear an active annunciation in the fixed-size list.
     *
     * @param type Annunciation type.
     * @param cancel True to remove the annunciation, false to add it if not already present.
     */
    void updateAnnunciation(AnnunciationType type, bool cancel)
    {
        if (cancel)
        {
            for (uint8_t i = 0U; i < activeAnnunciationCount; ++i)
            {
                if (activeAnnunciations[i] == type)
                {
                    for (uint8_t j = i; j + 1U < activeAnnunciationCount; ++j)
                    {
                        activeAnnunciations[j] = activeAnnunciations[j + 1U];
                    }
                    --activeAnnunciationCount;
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
            activeAnnunciations[activeAnnunciationCount++] = type;
        }
    }
};

#endif // HMI_STATE_H
