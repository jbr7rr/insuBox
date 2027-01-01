#ifndef HISTORY_TYPES_H
#define HISTORY_TYPES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

enum class LedgerEventType : uint8_t
{
    BOLUS_DELIVERED = 1U,
    BASAL_DELIVERED = 2U,
    BOLUS_ABORTED = 3U,
    PRIME = 4U,
    RETRACT = 5U,
    ALARM = 6U,
    FAULT = 7U,
    BROWNOUT_RECONCILED = 8U,
    BASAL_MISSED = 9U,
    REFERENCE_TIME = 10U,
    BASAL_RATE_CHANGED = 11U,
    TBR_STARTED = 12U,
    TBR_ENDED = 13U,
    BOLUS_PROGRAMMED = 14U,
    THERAPY_STATE_CHANGED = 15U,
    DAILY_TOTAL = 16U,
    TBR_CHANGED = 17U,
    BASAL_PROFILE_BLOCK_CHANGED = 18U,
    BASAL_TEMPLATE_ACTIVATED = 19U
};

namespace DailyTotalDetail
{
    constexpr uint32_t DATE_TIME_CHANGED_FLAG = 0x80000000U; ///< Set when the wall clock was shifted during that day.
    constexpr uint32_t BASAL_MASK = 0x7FFFFFFFU;             ///< Remaining bits hold daily basal in 0.001 U.
    constexpr uint16_t FIRST_DAY = 20089U;                   ///< 2025-01-01; older test pumps stored other values here.
} // namespace DailyTotalDetail

namespace ReferenceTimeCode
{
    constexpr uint16_t CLOCK_SET = 0U;          ///< First valid time since boot
    constexpr uint16_t CLOCK_ACKNOWLEDGED = 1U; ///< The user accepted a clock jump
    constexpr uint16_t OFFSET_CHANGED = 2U;     ///< Other time zone, or daylight saving time started or ended
} // namespace ReferenceTimeCode

namespace TherapyStateCode
{
    constexpr uint16_t STOPPED = 0U; ///< By the user
    constexpr uint16_t RESUMED = 1U;
} // namespace TherapyStateCode

namespace TbrEndCode
{
    constexpr uint16_t COMPLETED = 0U;   ///< Duration elapsed normally
    constexpr uint16_t CANCELED = 1U;    ///< Canceled by user or phone
    constexpr uint16_t ERROR_ABORT = 2U; ///< Interrupted by pump restart or fault
} // namespace TbrEndCode

namespace AnnunciationEventState
{
    constexpr uint16_t PENDING = 0U;   ///< Raised (default for existing log entries)
    constexpr uint16_t CONFIRMED = 1U; ///< Cleared / confirmed
    constexpr uint16_t AUDIT = 2U;     ///< Internal audit entry (not exported as an IDS annunciation)
} // namespace AnnunciationEventState

/**
 * @brief One entry of the pump history. It holds everything that is needed to report it, without other entries.
 *
 * | Type | `units` | `code` | low half of `detail` | high half of `detail` |
 * |---|---|---|---|---|
 * | `BOLUS_PROGRAMMED` | amount | bolus ID | activation type | - |
 * | `BOLUS_DELIVERED`, `BOLUS_ABORTED` | delivered | bolus ID | activation type | 1 = ended by a fault |
 * | `BROWNOUT_RECONCILED` | delivered | 1 = sensors disagree | activation type | bolus ID, 0 = basal |
 * | `BASAL_RATE_CHANGED` | new rate | - | old rate | - |
 * | `TBR_STARTED` | rate | minutes | old rate | - |
 * | `TBR_CHANGED` | rate | minutes | old rate | minutes since the start or last change |
 * | `TBR_ENDED` | rate that ended | 0 = completed, 1 = canceled, 2 = error abort | new rate | minutes it ran |
 * | `DAILY_TOTAL` | bolus | local day since 1970 | `DailyTotalDetail::BASAL_MASK`: basal, bit 31: date/time changed | |
 * | `BASAL_PROFILE_BLOCK_CHANGED` | rate | duration (minutes) | time block number (1..N) | template number (1..3) |
 * | `BASAL_TEMPLATE_ACTIVATED` | - | profile template type | old template number | new template number |
 * | `ALARM`, `FAULT` | - | `AnnunciationType` | `Annunciation Instance ID` (0 if unset) | `AnnunciationEventState` |
 * | `PRIME` | delivered | 0 = reached, 1 = aborted by user, 2 = error abort | - | - |
 *
 * Rates in `detail` are in 0.001 U/h, amounts in 0.001 U.
 */
struct LedgerLogEntry
{
    uint32_t sequence{0U};
    uint32_t detail{0U};
    int64_t timestamp{0};
    float units{0.0f};
    uint16_t code{0U};
    LedgerEventType type{LedgerEventType::BOLUS_DELIVERED};
};
static_assert(sizeof(LedgerLogEntry) == 24U, "Stored in flash: another size makes the history unreadable");

/// Packs two values into `LedgerLogEntry::detail`.
namespace history_detail
{
    constexpr uint32_t pack(uint16_t low, uint16_t high = 0U)
    {
        return static_cast<uint32_t>(low) | (static_cast<uint32_t>(high) << 16U);
    }

    constexpr uint16_t low(uint32_t detail)
    {
        return static_cast<uint16_t>(detail & 0xFFFFU);
    }

    constexpr uint16_t high(uint32_t detail)
    {
        return static_cast<uint16_t>(detail >> 16U);
    }

    /// Units or U/h to thousandths. Too large values become the maximum.
    inline uint32_t toMilli(float value, uint32_t max = UINT16_MAX)
    {
        const float milli = std::round(value * 1000.0f);
        return (milli > 0.0f) ? static_cast<uint32_t>(std::min(milli, static_cast<float>(max))) : 0U;
    }
} // namespace history_detail

/// Maximum number of IDS History Data records produced by one `LedgerLogEntry`.
constexpr uint32_t MAX_IDS_RECORDS_PER_ENTRY = 3U;

/**
 * @brief Return how many IDS History Data records one ledger entry exports (`0..MAX_IDS_RECORDS_PER_ENTRY`).
 *
 * Internal audit entries return `0` and consume no IDS sequence numbers.
 *
 * @param entry Pump history entry.
 * @return Number of exported IDS records.
 */
inline uint32_t idsRecordCount(const LedgerLogEntry &entry)
{
    if (!std::isfinite(entry.units))
    {
        return 0U;
    }
    const uint16_t high = history_detail::high(entry.detail);
    switch (entry.type)
    {
    case LedgerEventType::REFERENCE_TIME:
    case LedgerEventType::BASAL_TEMPLATE_ACTIVATED:
        return 1U;
    case LedgerEventType::BASAL_RATE_CHANGED:
    case LedgerEventType::THERAPY_STATE_CHANGED:
    case LedgerEventType::PRIME:
        return 2U;
    case LedgerEventType::BASAL_PROFILE_BLOCK_CHANGED:
        return (history_detail::low(entry.detail) <= 1U) ? 2U : 1U;
    case LedgerEventType::DAILY_TOTAL:
        return (entry.code >= DailyTotalDetail::FIRST_DAY) ? 2U : 0U;
    case LedgerEventType::BOLUS_PROGRAMMED:
    case LedgerEventType::BOLUS_DELIVERED:
    case LedgerEventType::BOLUS_ABORTED:
    case LedgerEventType::TBR_STARTED:
    case LedgerEventType::TBR_CHANGED:
    case LedgerEventType::TBR_ENDED:
        return 3U;
    case LedgerEventType::BROWNOUT_RECONCILED:
        return (high != 0U) ? 3U : 0U;
    case LedgerEventType::ALARM:
    case LedgerEventType::FAULT:
        return (entry.code != 0U &&
                (high == AnnunciationEventState::PENDING || high == AnnunciationEventState::CONFIRMED))
                   ? 3U
                   : 0U;
    default:
        return 0U;
    }
}

/// Ask for a part of the history. `HistoryPage` follows, also when it fails.
struct RequestHistoryPage
{
    uint32_t firstSequence{0U};
};

/// Entries in order, from `firstSequence` on or the oldest one that is left. Empty when there are no more.
struct HistoryPage
{
    static constexpr size_t MAX_ENTRIES = 16U;

    uint32_t firstSequence{0U}; ///< As requested.
    bool valid{false};          ///< False if the history could not be read.
    size_t count{0U};
    std::array<LedgerLogEntry, MAX_ENTRIES> entries{};
};

#endif // HISTORY_TYPES_H
