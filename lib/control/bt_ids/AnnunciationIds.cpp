#include "AnnunciationIds.h"

#include <cerrno>
#include <zephyr/random/random.h>
#include <zephyr/settings/settings.h>

#define LOG_LEVEL LOG_LEVEL_INF
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_annunciation_ids);

namespace
{
    constexpr char NEXT_ID_KEY[] = "ids/next_id";
}

uint16_t AnnunciationIds::start(uint16_t used)
{
    uint16_t stored = 0U;
    const ssize_t length = settings_load_one(NEXT_ID_KEY, &stored, sizeof(stored));
    // Without a stored value this is a new pump, or a failure that must not restart the IDs at 0.
    const bool loaded = (length == static_cast<ssize_t>(sizeof(stored)));
    if (!loaded && length != 0 && length != -ENOENT)
    {
        LOG_ERR("Failed to load the next annunciation ID (err %d)", static_cast<int>(length));
    }
    mReserved = 0U;
    mFirstId = loaded ? stored : sys_rand16_get();
    if (!reserve(used))
    {
        mFirstId = sys_rand16_get();
    }
    return mFirstId;
}

bool AnnunciationIds::reserve(uint16_t used)
{
    const auto left = static_cast<uint16_t>(mReserved - used);
    if (left > MARGIN && left <= BLOCK)
    {
        return true;
    }
    const auto reserved = static_cast<uint16_t>(used + BLOCK);
    const auto next = static_cast<uint16_t>(mFirstId + reserved);
    const int err = settings_save_one(NEXT_ID_KEY, &next, sizeof(next));
    if (err != 0)
    {
        LOG_ERR("Failed to reserve annunciation IDs (err %d)", err);
        return false;
    }
    mReserved = reserved;
    return true;
}
