#include "BasalProfileTransfer.h"

#include <zephyr/sys/util_macro.h>

bool BasalProfileTransfer::add(const BasalProfileRecord &record)
{
    for (uint8_t i = 0U; i < record.count; ++i)
    {
        const size_t index = static_cast<size_t>(record.firstIndex) - 1U + i;
        if (index >= mBlocks.size() || (mReceived & BIT(index)) != 0U)
        {
            reset();
            return false;
        }
        mBlocks[index] = record.blocks[i];
        mReceived |= BIT(index);
    }
    return true;
}

bool BasalProfileTransfer::finish(BasalProfile &profile)
{
    profile = {};
    uint32_t startMinute = 0U;
    while (profile.segmentCount < mBlocks.size() && (mReceived & BIT(profile.segmentCount)) != 0U &&
           startMinute < BasalProfile::MINUTES_PER_DAY)
    {
        const BasalProfileRecord::Block &block = mBlocks[profile.segmentCount];
        profile.segments[profile.segmentCount] = BasalSegment{static_cast<uint16_t>(startMinute), block.rateUph};
        startMinute += block.minutes;
        ++profile.segmentCount;
    }
    // Every received block must be used: one after a gap, or after the day is full, is an error.
    const bool isComplete = startMinute == BasalProfile::MINUTES_PER_DAY && mReceived == BIT_MASK(profile.segmentCount);
    reset();
    return isComplete;
}

void BasalProfileTransfer::reset()
{
    mBlocks = {};
    mReceived = 0U;
}
