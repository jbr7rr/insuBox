#ifndef ACTIVE_ANNUNCIATIONS_H
#define ACTIVE_ANNUNCIATIONS_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <pump/AnnunciationPolicy.h>
#include <pump/PumpServiceMessages.h>

/**
 * @brief Active annunciations, whether they were acknowledged, and the pump state that ends them.
 *
 * @details The pump screen and the Bluetooth interface each keep one, fed by the same events, so both show the
 * same alarms.
 */
struct ActiveAnnunciations
{
    static constexpr size_t MAX_ACTIVE_ANNUNCIATIONS = 8U;

    bool hasPumpState{false};
    PumpTherapySnapshot pump{};

    std::array<AnnunciationType, MAX_ACTIVE_ANNUNCIATIONS> activeAnnunciations{};
    std::array<bool, MAX_ACTIVE_ANNUNCIATIONS> annunciationAcknowledged{};
    std::array<uint16_t, MAX_ACTIVE_ANNUNCIATIONS> annunciationSequence{}; ///< Counts up with every new annunciation.
    uint8_t activeAnnunciationCount{0U};
    uint16_t nextAnnunciationSequence{0U};
    bool systemIssueFromUsb{false};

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
     * @brief Check whether an active annunciation has been acknowledged.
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
     * @brief Acknowledge an active annunciation (clearing one-shot notices, silencing persistent faults).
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
                if (annunciation_policy::clearsOnAcknowledge(type) || clearNonLockoutSystemIssue)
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
     * @brief Find the most serious annunciation that is not acknowledged yet.
     *
     * @return Index into `activeAnnunciations`, or `std::nullopt` if there is none.
     */
    std::optional<uint8_t> highestUnacknowledgedIndex() const
    {
        std::optional<uint8_t> best{};
        for (uint8_t i = 0U; i < activeAnnunciationCount; ++i)
        {
            if (!annunciationAcknowledged[i] &&
                (!best.has_value() || annunciation_policy::priority(activeAnnunciations[i]) >
                                          annunciation_policy::priority(activeAnnunciations[*best])))
            {
                best = i;
            }
        }
        return best;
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
     * @details When the list is full, a more serious annunciation replaces the least serious one.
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
                    removeAt(i);
                    return;
                }
            }
            return;
        }

        if (hasAnnunciation(type) || !makeRoomFor(type))
        {
            return;
        }
        activeAnnunciations[activeAnnunciationCount] = type;
        annunciationAcknowledged[activeAnnunciationCount] = false;
        annunciationSequence[activeAnnunciationCount] = nextAnnunciationSequence;
        ++nextAnnunciationSequence;
        ++activeAnnunciationCount;
        if (type == AnnunciationType::SYSTEM_ISSUE)
        {
            systemIssueFromUsb = hasPumpState && pump.usbConnected && !pump.faultLockout;
        }
    }

private:
    void removeAt(uint8_t index)
    {
        if (index >= activeAnnunciationCount)
        {
            return;
        }
        for (uint8_t i = index; i + 1U < activeAnnunciationCount; ++i)
        {
            activeAnnunciations[i] = activeAnnunciations[i + 1U];
            annunciationAcknowledged[i] = annunciationAcknowledged[i + 1U];
            annunciationSequence[i] = annunciationSequence[i + 1U];
        }
        --activeAnnunciationCount;
        activeAnnunciations[activeAnnunciationCount] = AnnunciationType::SYSTEM_ISSUE;
        annunciationAcknowledged[activeAnnunciationCount] = false;
        annunciationSequence[activeAnnunciationCount] = 0U;
    }

    bool makeRoomFor(AnnunciationType type)
    {
        if (activeAnnunciationCount < MAX_ACTIVE_ANNUNCIATIONS)
        {
            return true;
        }
        uint8_t lowest = 0U;
        for (uint8_t i = 1U; i < activeAnnunciationCount; ++i)
        {
            if (annunciation_policy::priority(activeAnnunciations[i]) <
                annunciation_policy::priority(activeAnnunciations[lowest]))
            {
                lowest = i;
            }
        }
        if (annunciation_policy::priority(type) <= annunciation_policy::priority(activeAnnunciations[lowest]))
        {
            return false;
        }
        removeAt(lowest);
        return true;
    }
};

#endif // ACTIVE_ANNUNCIATIONS_H
