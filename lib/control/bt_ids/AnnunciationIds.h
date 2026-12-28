#ifndef ANNUNCIATION_IDS_H
#define ANNUNCIATION_IDS_H

#include <cstdint>

/**
 * @brief Reserves annunciation instance IDs in flash, so a phone never sees an ID again after a restart.
 *
 * @details IDs are reserved in blocks, so not every alarm writes to flash. An alarm is never held back by a storage
 * failure: when nothing can be reserved at boot the IDs start at a random number instead.
 */
class AnnunciationIds
{
public:
    static constexpr uint16_t BLOCK = 32U;
    static constexpr uint16_t MARGIN = 8U; ///< Reserve the next block when this few are left.

    /**
     * @brief Load the first free ID and reserve the first block. Call once, after the settings are loaded.
     *
     * @param used Number of annunciations already raised since boot.
     * @return Instance ID of the first annunciation since boot.
     */
    uint16_t start(uint16_t used);

    /**
     * @brief Reserve the next block when the current one is almost used up.
     *
     * @param used Number of annunciations raised since boot.
     * @return False when the reservation could not be saved and has to be tried again.
     */
    bool reserve(uint16_t used);

private:
    uint16_t mFirstId{0U};
    uint16_t mReserved{0U}; ///< Number of IDs since boot that are safely stored.
};

#endif // ANNUNCIATION_IDS_H
