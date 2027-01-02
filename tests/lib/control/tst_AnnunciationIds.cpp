#include "AnnunciationIds.h"
#include "fakes.h"

#include <cerrno>
#include <cstring>
#include <gtest/gtest.h>
#include <zephyr/settings/settings.h>

FakeSettings gSettings;

ssize_t settings_load_one(const char *name, void *buf, size_t length)
{
    if (gSettings.loadError != 0)
    {
        return gSettings.loadError;
    }
    if (name != nullptr && std::strcmp(name, "ids/feat_ack") == 0)
    {
        if (!gSettings.featuresStored.has_value() || length != gSettings.featuresStored->size())
        {
            return 0;
        }
        memcpy(buf, gSettings.featuresStored->data(), gSettings.featuresStored->size());
        return static_cast<ssize_t>(gSettings.featuresStored->size());
    }
    if (!gSettings.stored.has_value() || length != sizeof(uint16_t))
    {
        return 0;
    }
    memcpy(buf, &*gSettings.stored, sizeof(uint16_t));
    return sizeof(uint16_t);
}

int settings_save_one(const char *name, const void *value, size_t length)
{
    ++gSettings.saves;
    if (name != nullptr && std::strcmp(name, "ids/feat_ack") == 0)
    {
        if (gSettings.saveError != 0 || length != 8U)
        {
            return gSettings.saveError;
        }
        std::array<uint8_t, 8> next{};
        memcpy(next.data(), value, next.size());
        gSettings.featuresStored = next;
        return 0;
    }
    if (gSettings.saveError != 0 || length != sizeof(uint16_t))
    {
        return gSettings.saveError;
    }
    uint16_t next = 0U;
    memcpy(&next, value, sizeof(next));
    gSettings.stored = next;
    return 0;
}

class AnnunciationIdsTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        gSettings = {};
        gSettings.stored = 32U;
    }
};

TEST_F(AnnunciationIdsTest, start_Should_ReserveBlockBeforeFirstAlarm)
{
    AnnunciationIds ids;
    EXPECT_EQ(ids.start(0U), 32U);
    EXPECT_EQ(gSettings.stored, 64U);
}

TEST_F(AnnunciationIdsTest, start_Should_ContinueAfterReservedIds_When_Restarted)
{
    AnnunciationIds before;
    (void)before.start(0U);
    AnnunciationIds after;
    EXPECT_EQ(after.start(0U), 64U);
}

TEST_F(AnnunciationIdsTest, start_Should_CountAlarmsRaisedBeforeIt)
{
    AnnunciationIds ids;
    (void)ids.start(3U);
    EXPECT_EQ(gSettings.stored, 32U + 3U + AnnunciationIds::BLOCK);
}

TEST_F(AnnunciationIdsTest, start_Should_NotUseStoredId_When_SaveFails)
{
    // act: the next boot will load 32 again, so this one must not use it
    gSettings.saveError = -EIO;
    AnnunciationIds ids;
    const uint16_t first = ids.start(0U);

    // assert
    EXPECT_NE(first, 32U);
    gSettings.saveError = 0;
    EXPECT_TRUE(ids.reserve(1U));
    EXPECT_EQ(gSettings.stored, static_cast<uint16_t>(first + 1U + AnnunciationIds::BLOCK));
}

TEST_F(AnnunciationIdsTest, start_Should_NotRestartAtZero_When_LoadFails)
{
    gSettings.loadError = -EIO;
    AnnunciationIds ids;
    EXPECT_NE(ids.start(0U), 0U);
}

TEST_F(AnnunciationIdsTest, reserve_Should_OnlyWrite_When_BlockIsAlmostUsed)
{
    AnnunciationIds ids;
    (void)ids.start(0U);
    EXPECT_TRUE(ids.reserve(AnnunciationIds::BLOCK - AnnunciationIds::MARGIN - 1U));
    EXPECT_EQ(gSettings.saves, 1);
    EXPECT_TRUE(ids.reserve(AnnunciationIds::BLOCK - AnnunciationIds::MARGIN));
    EXPECT_EQ(gSettings.saves, 2);
}

TEST_F(AnnunciationIdsTest, reserve_Should_TryAgain_When_SaveFailed)
{
    AnnunciationIds ids;
    (void)ids.start(0U);
    gSettings.saveError = -EIO;
    EXPECT_FALSE(ids.reserve(30U));
    gSettings.saveError = 0;
    EXPECT_TRUE(ids.reserve(30U));
    EXPECT_EQ(gSettings.stored, 32U + 30U + AnnunciationIds::BLOCK);
}
