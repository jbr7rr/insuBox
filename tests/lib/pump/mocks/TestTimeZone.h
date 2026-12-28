#ifndef TEST_TIME_ZONE_H
#define TEST_TIME_ZONE_H

#include <cstring>
#include <gtest/gtest.h>
#include <pump/DeliveryLedger.h>
#include <utils/TimeZonePlaces.h>

/**
 * @brief Get the setting for a place in the list.
 *
 * @param name IANA name.
 */
inline TimeZoneSetting placeSetting(const char *name)
{
    TimeZoneSetting setting{};
    for (size_t i = 0U; i < TIME_ZONE_PLACES.size(); ++i)
    {
        if (std::strcmp(TIME_ZONE_PLACES[i].name, name) == 0)
        {
            setting.source = TimeZoneSource::PLACE;
            setting.placeIndex = static_cast<uint8_t>(i);
        }
    }
    EXPECT_TRUE(setting.isValid()) << name;
    return setting;
}

/**
 * @brief Prepare storage of a pump that is set to UTC. Without a time zone the pump does not deliver.
 */
inline void storeUtcTimeZone(IStorage &storage)
{
    TimeZoneSetting setting{};
    setting.source = TimeZoneSource::OTHER;
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), 0);
    ASSERT_EQ(ledger.setTimeZoneSetting(setting), 0);
}

#endif // TEST_TIME_ZONE_H
