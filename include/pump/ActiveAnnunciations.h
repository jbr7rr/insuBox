#ifndef ACTIVE_ANNUNCIATIONS_H
#define ACTIVE_ANNUNCIATIONS_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <pump/AnnunciationPolicy.h>
#include <pump/SafetyTypes.h>

/**
 * @brief Pump condition snapshot used to clear condition-based annunciations when recovered.
 */
struct AnnunciationReconcileState
{
    bool faultLockout{false};
    uint8_t faultLockoutMask{FaultLockoutFlags::NONE};
    bool usbConnected{false};
    bool therapyStopUnsaved{false};
    bool reservoirAttached{false};
    bool reservoirLevelKnown{false};
    float reservoirLevelUnits{0.0f};
    bool primed{false};
};

/**
 * @brief Authoritative list of active annunciations, acknowledgement, and snooze state.
 *
 * @details Owned and maintained by `PumpService` and broadcast inside `PumpTherapySnapshot`
 * so the pump screen and the Bluetooth interface always present the exact same alarms.
 */
struct ActiveAnnunciations
{
    static constexpr size_t MAX_ACTIVE_ANNUNCIATIONS = 8U;

    std::array<AnnunciationType, MAX_ACTIVE_ANNUNCIATIONS> activeAnnunciations{};
    std::array<bool, MAX_ACTIVE_ANNUNCIATIONS> annunciationAcknowledged{};
    std::array<bool, MAX_ACTIVE_ANNUNCIATIONS> annunciationSnoozed{};
    std::array<uint16_t, MAX_ACTIVE_ANNUNCIATIONS> annunciationSequence{}; ///< Counts up with every new annunciation.
    uint8_t activeAnnunciationCount{0U};
    uint16_t nextAnnunciationSequence{0U};
    bool systemIssueFromUsb{false};

    /**
     * @brief Return the instance sequence number of an active annunciation, if present.
     *
     * @param type Annunciation type to search for.
     * @return Instance sequence number, or `std::nullopt` if not active.
     */
    std::optional<uint16_t> sequenceOf(AnnunciationType type) const
    {
        for (uint8_t i = 0U; i < activeAnnunciationCount; ++i)
        {
            if (activeAnnunciations[i] == type)
            {
                return annunciationSequence[i];
            }
        }
        return std::nullopt;
    }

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
     * @brief Check whether an active annunciation is currently snoozed.
     *
     * @param type Annunciation type to query.
     * @return True if active, unacknowledged, and snoozed; false otherwise.
     */
    bool isAnnunciationSnoozed(AnnunciationType type) const
    {
        for (uint8_t i = 0U; i < activeAnnunciationCount; ++i)
        {
            if (activeAnnunciations[i] == type)
            {
                return !annunciationAcknowledged[i] && annunciationSnoozed[i];
            }
        }
        return false;
    }

    /**
     * @brief Acknowledge an active annunciation (clearing one-shot notices, silencing persistent faults).
     *
     * @param type Annunciation type to acknowledge.
     * @param allowClearSystemIssue True when `SYSTEM_ISSUE` has no ongoing lockout/USB/unsaved-stop cause.
     * @return True if found and updated, false if not active.
     */
    bool acknowledgeAnnunciation(AnnunciationType type, bool allowClearSystemIssue = false)
    {
        for (uint8_t i = 0U; i < activeAnnunciationCount; ++i)
        {
            if (activeAnnunciations[i] == type)
            {
                const bool clearNonLockoutSystemIssue =
                    (type == AnnunciationType::SYSTEM_ISSUE) && allowClearSystemIssue;
                if (annunciation_policy::clearsOnAcknowledge(type) || clearNonLockoutSystemIssue)
                {
                    (void)updateAnnunciation(type, true);
                }
                else
                {
                    annunciationAcknowledged[i] = true;
                    annunciationSnoozed[i] = false;
                }
                return true;
            }
        }
        return false;
    }

    /**
     * @brief Mark or clear snooze state for an unacknowledged active annunciation.
     *
     * @param type Annunciation type to update.
     * @param snoozed True to snooze, false to un-snooze.
     * @return True if the snoozed flag changed, false otherwise.
     */
    bool setAnnunciationSnoozed(AnnunciationType type, bool snoozed)
    {
        for (uint8_t i = 0U; i < activeAnnunciationCount; ++i)
        {
            if (activeAnnunciations[i] == type)
            {
                if (annunciationAcknowledged[i] || annunciationSnoozed[i] == snoozed)
                {
                    return false;
                }
                annunciationSnoozed[i] = snoozed;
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
     * @param excludeSnoozed When true, skip annunciations that are currently snoozed.
     * @return Index into `activeAnnunciations`, or `std::nullopt` if there is none.
     */
    std::optional<uint8_t> highestUnacknowledgedIndex(bool excludeSnoozed = false) const
    {
        std::optional<uint8_t> best{};
        for (uint8_t i = 0U; i < activeAnnunciationCount; ++i)
        {
            if (!annunciationAcknowledged[i] && (!excludeSnoozed || !annunciationSnoozed[i]) &&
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
     * @details Retains `SYSTEM_ISSUE` while `state.faultLockout` is true, and never clears
     * hardware/sensor faults without a matching recovery condition (e.g. `OCCLUSION_DETECTED`).
     *
     * @param state Current pump state used for recovery checks.
     */
    void reconcilePumpState(const AnnunciationReconcileState &state)
    {
        const bool storageFault = (state.faultLockoutMask & FaultLockoutFlags::STORAGE) != 0U ||
                                  (state.faultLockout && state.faultLockoutMask == FaultLockoutFlags::NONE);
        if (!storageFault && !state.usbConnected && !state.therapyStopUnsaved &&
            (systemIssueFromUsb || isAnnunciationAcknowledged(AnnunciationType::SYSTEM_ISSUE)))
        {
            (void)updateAnnunciation(AnnunciationType::SYSTEM_ISSUE, true);
        }
        if (state.reservoirAttached)
        {
            (void)updateAnnunciation(AnnunciationType::RESERVOIR_ISSUE, true);
        }
        const bool emptyLatched = (state.faultLockoutMask & FaultLockoutFlags::RESERVOIR_EMPTY) != 0U;
        if (!emptyLatched && state.reservoirLevelKnown && state.reservoirLevelUnits > 0.0f)
        {
            (void)updateAnnunciation(AnnunciationType::RESERVOIR_EMPTY, true);
        }
        if (state.primed)
        {
            (void)updateAnnunciation(AnnunciationType::PRIMING_ISSUE, true);
            (void)updateAnnunciation(AnnunciationType::INFUSION_SET_INCOMPLETE, true);
        }
    }

    /**
     * @brief Record or clear an active annunciation in the fixed-size list.
     *
     * @details When the list is full, a more serious annunciation replaces the least serious one.
     *
     * @param type Annunciation type.
     * @param cancel True to remove the annunciation, false to add it if not already present.
     * @param usbOnlySystemIssue True when raising a `SYSTEM_ISSUE` caused only by USB connection without fault lockout.
     * @return True if the list was modified, false otherwise.
     */
    bool updateAnnunciation(AnnunciationType type, bool cancel, bool usbOnlySystemIssue = false)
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
                    return true;
                }
            }
            return false;
        }

        if (hasAnnunciation(type) || !makeRoomFor(type))
        {
            return false;
        }
        activeAnnunciations[activeAnnunciationCount] = type;
        annunciationAcknowledged[activeAnnunciationCount] = false;
        annunciationSnoozed[activeAnnunciationCount] = false;
        annunciationSequence[activeAnnunciationCount] = nextAnnunciationSequence;
        ++nextAnnunciationSequence;
        ++activeAnnunciationCount;
        if (type == AnnunciationType::SYSTEM_ISSUE)
        {
            systemIssueFromUsb = usbOnlySystemIssue;
        }
        return true;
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
            annunciationSnoozed[i] = annunciationSnoozed[i + 1U];
            annunciationSequence[i] = annunciationSequence[i + 1U];
        }
        --activeAnnunciationCount;
        activeAnnunciations[activeAnnunciationCount] = AnnunciationType::SYSTEM_ISSUE;
        annunciationAcknowledged[activeAnnunciationCount] = false;
        annunciationSnoozed[activeAnnunciationCount] = false;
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
