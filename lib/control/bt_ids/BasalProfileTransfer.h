#ifndef BASAL_PROFILE_TRANSFER_H
#define BASAL_PROFILE_TRANSFER_H

#include <array>
#include <cstdint>
#include <pump/SafetyTypes.h>

/**
 * @brief One write of up to three time blocks of a basal profile (IDS 4.6.2.10).
 */
struct BasalProfileRecord
{
    static constexpr uint8_t MAX_BLOCKS = 3U;

    struct Block
    {
        uint16_t minutes{0U};
        float rateUph{0.0f};
    };

    bool isLast{false};
    uint8_t firstIndex{0U}; ///< Counts from 1.
    uint8_t count{0U};
    std::array<Block, MAX_BLOCKS> blocks{};
};

/**
 * @brief Collects a basal profile that a phone sends in several writes. Nothing is used until it is complete.
 */
class BasalProfileTransfer
{
public:
    /**
     * @brief Add the blocks of one write.
     *
     * @param record Blocks whose index is within the supported range.
     * @return False if a block was sent before. The transfer then starts again from nothing.
     */
    bool add(const BasalProfileRecord &record);

    /**
     * @brief Check and build the profile, and end the transfer.
     *
     * @param profile Receives the profile.
     * @return False if a block is missing or the blocks do not add up to 24 hours.
     */
    bool finish(BasalProfile &profile);

    /**
     * @brief Forget everything that was received.
     */
    void reset();

private:
    std::array<BasalProfileRecord::Block, BasalProfile::MAX_SEGMENTS> mBlocks{};
    uint32_t mReceived{0U}; ///< One bit for each block.
};

#endif // BASAL_PROFILE_TRANSFER_H
