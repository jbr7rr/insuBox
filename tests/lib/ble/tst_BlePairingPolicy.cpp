#include <ble/BlePairingPolicy.h>
#include <gtest/gtest.h>

using namespace ble_pairing_policy;

namespace
{
    constexpr size_t MAX_PHONES = 2U;
}

TEST(BlePairingPolicyTest, advertisingMode_Should_BeOff_When_NoPhoneIsBonded)
{
    EXPECT_EQ(advertisingMode(false, false, 0U, MAX_PHONES), AdvertisingMode::OFF);
}

TEST(BlePairingPolicyTest, advertisingMode_Should_ReachOnlyTheKnownPhone_When_Bonded)
{
    EXPECT_EQ(advertisingMode(false, true, 0U, MAX_PHONES), AdvertisingMode::KNOWN_PHONE);
    EXPECT_EQ(advertisingMode(false, true, 1U, MAX_PHONES), AdvertisingMode::OFF);
}

TEST(BlePairingPolicyTest, advertisingMode_Should_BeOpen_While_WindowIsOpenAndALinkIsFree)
{
    EXPECT_EQ(advertisingMode(true, false, 0U, MAX_PHONES), AdvertisingMode::PAIRING);
    EXPECT_EQ(advertisingMode(true, true, 1U, MAX_PHONES), AdvertisingMode::PAIRING);
    EXPECT_EQ(advertisingMode(true, true, MAX_PHONES, MAX_PHONES), AdvertisingMode::OFF);
}

TEST(BlePairingPolicyTest, mayConnect_Should_RefuseUnknownDevices_When_WindowIsClosed)
{
    EXPECT_FALSE(mayConnect(false, false));
    EXPECT_TRUE(mayConnect(false, true));
    EXPECT_TRUE(mayConnect(true, false));
}

TEST(BlePairingPolicyTest, mayPair_Should_RefusePhones_When_WindowIsClosed)
{
    EXPECT_FALSE(mayPair(false, true));
    EXPECT_TRUE(mayPair(true, true));
    EXPECT_TRUE(mayPair(false, false));
}

TEST(BlePairingPolicyTest, shouldRequestSecurity_Should_AskOnlyTheKnownPhone_When_WindowIsClosed)
{
    EXPECT_TRUE(shouldRequestSecurity(false, true));
    EXPECT_FALSE(shouldRequestSecurity(false, false));
    EXPECT_FALSE(shouldRequestSecurity(true, true));
    EXPECT_FALSE(shouldRequestSecurity(true, false));
}
