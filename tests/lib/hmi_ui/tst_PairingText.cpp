#include "PairingText.h"

#include <gtest/gtest.h>
#include <string>

using namespace hmi_ui;

namespace
{
    std::string status(BtPairingState state, uint32_t remainingSec, bool hasPhone = false)
    {
        char text[64] = {};
        formatPairingStatus(text, sizeof(text), state, remainingSec, hasPhone);
        return text;
    }
}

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

TEST(PairingTextTest, formatPairingStatus_Should_TellWhatHappens)
{
    EXPECT_EQ(status(BtPairingState::OPEN, 65U), "Select InsuBox on phone\nOpen for 1:05");
    EXPECT_EQ(status(BtPairingState::OPEN, 120U, true), "Replaces current phone\nOpen for 2:00");
    EXPECT_EQ(status(BtPairingState::FAILED, 9U), "Pairing failed, try again\nOpen for 0:09");
    EXPECT_EQ(status(BtPairingState::SUCCEEDED, 0U), "Phone paired");
    EXPECT_EQ(status(BtPairingState::CLOSED, 0U), "Pairing closed.\nGo back to try again.");
}
