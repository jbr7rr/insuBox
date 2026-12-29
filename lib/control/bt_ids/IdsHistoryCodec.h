#ifndef IDS_HISTORY_CODEC_H
#define IDS_HISTORY_CODEC_H

#include "IdsReadModel.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <pump/HistoryTypes.h>

/**
 * @brief Turns entries of the pump history into IDD History Data records (IDS 4.9). No state, no Bluetooth calls.
 *
 * Every entry gets its own Reference Time record, in UTC. So it can be read without the entries before it.
 */
namespace ids_history_codec
{
    /// Record numbers reserved for one entry, so a number never changes and needs no storage. Not all are used.
    constexpr uint32_t NUMBERS_PER_ENTRY = 4U;

    struct Records
    {
        std::array<IdsPacket, 3> packets{};
        size_t count{0U};
    };

    /**
     * @brief Encode one entry.
     *
     * @param entry Entry of the pump history.
     * @return Its records in order. Record `i` has number `entry.sequence * NUMBERS_PER_ENTRY + i`. Empty if IDS has no
     * event for this entry.
     */
    Records encode(const LedgerLogEntry &entry);
} // namespace ids_history_codec

#endif // IDS_HISTORY_CODEC_H
