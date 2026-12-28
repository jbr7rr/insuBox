#include "DeviceIdentity.h"

#include <gtest/gtest.h>
#include <string>

namespace
{
    constexpr std::array<uint8_t, 8> NRF_ID = {0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF};
}

TEST(DeviceIdentityTest, serialNumber_Should_ShowWholeId)
{
    EXPECT_STREQ(device_identity::serialNumber(NRF_ID.data(), 8U).data(), "IB-0123456789ABCDEF");
    EXPECT_STREQ(device_identity::serialNumber(NRF_ID.data(), 6U).data(), "IB-0123456789AB");
}

TEST(DeviceIdentityTest, systemIdentifier_Should_UseLastFiveBytes)
{
    EXPECT_EQ(device_identity::systemIdentifier(NRF_ID.data(), 8U), 0x6789ABCDEFULL);
    EXPECT_EQ(device_identity::systemIdentifier(NRF_ID.data(), 4U), 0x01234567ULL);
}

TEST(DeviceIdentityTest, invalidId_Should_GiveNothing)
{
    EXPECT_STREQ(device_identity::serialNumber(nullptr, 8U).data(), "");
    EXPECT_STREQ(device_identity::serialNumber(NRF_ID.data(), 0U).data(), "");
    EXPECT_STREQ(device_identity::serialNumber(NRF_ID.data(), 9U).data(), "");
    EXPECT_EQ(device_identity::systemIdentifier(nullptr, 8U), 0U);
}
