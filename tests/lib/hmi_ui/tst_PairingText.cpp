#include "PairingText.h"

#include <gtest/gtest.h>

using namespace hmi_ui;

TEST(PairingTextTest, formatPasskey_Should_KeepLeadingZeros)
{
    char text[7] = {};
    ASSERT_TRUE(formatPasskey(text, sizeof(text), 1234U));
    EXPECT_STREQ(text, "001234");
    ASSERT_TRUE(formatPasskey(text, sizeof(text), 0U));
    EXPECT_STREQ(text, "000000");
}

TEST(PairingTextTest, formatPasskey_Should_RefuseInvalidInput)
{
    char text[7] = {};
    EXPECT_FALSE(formatPasskey(nullptr, sizeof(text), 1U));
    EXPECT_FALSE(formatPasskey(text, 6U, 1U));
    EXPECT_FALSE(formatPasskey(text, sizeof(text), MAX_PASSKEY + 1U));
}

TEST(PairingTextTest, pairingText_Should_TellWhatHappens)
{
    EXPECT_STREQ(pairingText(BtPairingState::OPEN, 65U, false).detail, "Select InsuBox on your phone");
    EXPECT_STREQ(pairingText(BtPairingState::OPEN, 65U, true).detail, "Replaces the current phone");
    EXPECT_STREQ(pairingText(BtPairingState::FAILED, 9U, false).status, "Pairing failed");
    EXPECT_STREQ(pairingText(BtPairingState::SUCCEEDED, 0U, false).status, "Phone paired");
    EXPECT_STREQ(pairingText(BtPairingState::CLOSED, 0U, false).status, "Pairing closed");
    EXPECT_STREQ(pairingText(BtPairingState::OPEN, 0U, false).status, "Pairing closed");
}

TEST(PairingTextTest, formatCountdown_Should_ShowMinutesAndSeconds_While_TimeIsLeft)
{
    char text[8] = {};
    formatCountdown(text, sizeof(text), 120U);
    EXPECT_STREQ(text, "2:00");
    formatCountdown(text, sizeof(text), 9U);
    EXPECT_STREQ(text, "0:09");
    formatCountdown(text, sizeof(text), 0U);
    EXPECT_STREQ(text, "");
    formatCountdown(nullptr, sizeof(text), 9U);
}
