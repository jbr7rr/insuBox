#include <pump/insubox/posSensor/PosLutStore.h>

#include <gtest/gtest.h>

#include <array>
#include <cerrno>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace
{
    /// Settings stand-in that survives a "reboot" (a new PosLutStore) and can fail each operation.
    class FakeLutKeyValueStore : public ILutKeyValueStore
    {
    public:
        std::map<std::string, std::vector<uint8_t>> values;
        bool failRead = false;
        bool failWrite = false;
        bool failErase = false;

        int read(const char *key, uint8_t *buf, size_t bufLen) override
        {
            if (failRead)
            {
                return -EIO;
            }
            const auto it = values.find(key);
            if (it == values.end())
            {
                return 0;
            }
            std::memcpy(buf, it->second.data(), std::min(bufLen, it->second.size()));
            return static_cast<int>(it->second.size());
        }

        int write(const char *key, const uint8_t *data, size_t len) override
        {
            if (failWrite)
            {
                return -EIO;
            }
            values[key] = std::vector<uint8_t>(data, data + len);
            return 0;
        }

        int erase(const char *key) override
        {
            if (failErase)
            {
                return -EIO;
            }
            values.erase(key);
            return 0;
        }

        void heal()
        {
            failRead = false;
            failWrite = false;
            failErase = false;
        }
    };

    constexpr size_t LUT_BYTES = 16U;
    using Lut = std::array<uint8_t, LUT_BYTES>;

    Lut makeLut(uint8_t seed)
    {
        Lut lut{};
        for (size_t i = 0; i < lut.size(); ++i)
        {
            lut[i] = static_cast<uint8_t>(seed + i);
        }
        return lut;
    }

    class PosLutStoreTest : public ::testing::Test
    {
    protected:
        FakeLutKeyValueStore mKv;
        const Lut mOldLut = makeLut(10U);
        const Lut mNewLut = makeLut(100U);

        /// A unit that passed calibration once and then rebooted.
        void calibrateOnce()
        {
            PosLutStore firstBoot(mKv);
            ASSERT_TRUE(firstBoot.beginSweep());
            ASSERT_TRUE(firstBoot.commitPassed(mOldLut.data(), mOldLut.size()));
        }
    };
} // namespace

TEST_F(PosLutStoreTest, PassedSweepLoadsAtTheNextBoot)
{
    // Arrange
    calibrateOnce();
    PosLutStore reboot(mKv);
    Lut loaded{};

    // Act
    const bool ok = reboot.loadAtBoot(loaded.data(), loaded.size());

    // Assert
    EXPECT_TRUE(ok);
    EXPECT_EQ(loaded, mOldLut);
    EXPECT_FALSE(reboot.isSavedLutBlocked());
}

TEST_F(PosLutStoreTest, DoubleStorageFailureAfterAFailedSweepKeepsTheOldLutBlockedUntilANewPass)
{
    // Arrange — old LUT is trusted; a new sweep starts, fails, and storage refuses every write while rejecting
    calibrateOnce();
    {
        PosLutStore boot(mKv);
        Lut loaded{};
        ASSERT_TRUE(boot.loadAtBoot(loaded.data(), loaded.size()));
        ASSERT_TRUE(boot.beginSweep());
        mKv.failWrite = true;
        mKv.failErase = true;
        EXPECT_FALSE(boot.rejectSaved());
        EXPECT_TRUE(boot.isSavedLutBlocked());
    }
    ASSERT_EQ(mKv.values[PosLutStore::LUT_KEY].size(), LUT_BYTES); // the rejected table is still stored
    mKv.heal();

    // Act 1 — reboot with storage working again
    PosLutStore reboot(mKv);
    Lut loaded{};
    const bool loadedAtBoot = reboot.loadAtBoot(loaded.data(), loaded.size());

    // Assert 1 — the marker blocks the rejected table, also for a later stopped sweep
    EXPECT_FALSE(loadedAtBoot);
    EXPECT_TRUE(reboot.isSavedLutBlocked());
    ASSERT_TRUE(reboot.beginSweep());
    EXPECT_EQ(reboot.restoreAfterStop(loaded.data(), loaded.size()), LutRestoreResult::NO_TRUSTED_LUT);

    // Act 2 — a new sweep passes, then reboot
    ASSERT_TRUE(reboot.beginSweep());
    ASSERT_TRUE(reboot.commitPassed(mNewLut.data(), mNewLut.size()));
    PosLutStore secondReboot(mKv);
    Lut reloaded{};

    // Assert 2
    EXPECT_TRUE(secondReboot.loadAtBoot(reloaded.data(), reloaded.size()));
    EXPECT_EQ(reloaded, mNewLut);
}

TEST_F(PosLutStoreTest, DeliberateStopRestoresTheTrustedLutNowAndAfterReboot)
{
    // Arrange
    calibrateOnce();
    PosLutStore boot(mKv);
    Lut loaded{};
    ASSERT_TRUE(boot.loadAtBoot(loaded.data(), loaded.size()));
    ASSERT_TRUE(boot.beginSweep());

    // Act
    Lut restored{};
    const LutRestoreResult result = boot.restoreAfterStop(restored.data(), restored.size());
    PosLutStore reboot(mKv);
    Lut reloaded{};
    const bool loadedAtBoot = reboot.loadAtBoot(reloaded.data(), reloaded.size());

    // Assert
    EXPECT_EQ(result, LutRestoreResult::RESTORED);
    EXPECT_EQ(restored, mOldLut);
    EXPECT_TRUE(loadedAtBoot);
    EXPECT_EQ(reloaded, mOldLut);
}

TEST_F(PosLutStoreTest, StopWithoutASavedLutLeavesTheUnitUncalibrated)
{
    // Arrange
    PosLutStore boot(mKv);
    ASSERT_TRUE(boot.beginSweep());
    Lut restored{};

    // Act
    const LutRestoreResult result = boot.restoreAfterStop(restored.data(), restored.size());

    // Assert
    EXPECT_EQ(result, LutRestoreResult::NO_TRUSTED_LUT);
    EXPECT_EQ(mKv.values.count(PosLutStore::SWEEP_MARKER_KEY), 0U);
}

TEST_F(PosLutStoreTest, StopThatCannotRemoveTheMarkerReportsAStorageErrorAndStaysBlockedAtBoot)
{
    // Arrange
    calibrateOnce();
    PosLutStore boot(mKv);
    ASSERT_TRUE(boot.beginSweep());
    mKv.failErase = true;
    Lut restored{};

    // Act
    const LutRestoreResult result = boot.restoreAfterStop(restored.data(), restored.size());
    mKv.heal();
    PosLutStore reboot(mKv);
    Lut reloaded{};

    // Assert
    EXPECT_EQ(result, LutRestoreResult::STORAGE_ERROR);
    EXPECT_FALSE(reboot.loadAtBoot(reloaded.data(), reloaded.size()));
}

TEST_F(PosLutStoreTest, PowerLossMidSweepBootsUncalibrated)
{
    // Arrange
    calibrateOnce();
    {
        PosLutStore boot(mKv);
        ASSERT_TRUE(boot.beginSweep()); // power is lost before the sweep ends
    }
    PosLutStore reboot(mKv);
    Lut loaded{};

    // Act
    const bool ok = reboot.loadAtBoot(loaded.data(), loaded.size());

    // Assert
    EXPECT_FALSE(ok);
    EXPECT_TRUE(reboot.isSavedLutBlocked());
}

TEST_F(PosLutStoreTest, SweepDoesNotStartWhenTheMarkerCannotBeSaved)
{
    // Arrange
    calibrateOnce();
    PosLutStore boot(mKv);
    mKv.failWrite = true;

    // Act
    const bool started = boot.beginSweep();
    mKv.heal();
    PosLutStore reboot(mKv);
    Lut loaded{};

    // Assert — nothing changed: the trusted LUT still loads
    EXPECT_FALSE(started);
    EXPECT_TRUE(reboot.loadAtBoot(loaded.data(), loaded.size()));
}

TEST_F(PosLutStoreTest, BootFailsClosedOnReadErrorsOrAWrongSizeRecord)
{
    // Arrange
    calibrateOnce();
    Lut loaded{};

    // Act and assert — marker or LUT cannot be read
    mKv.failRead = true;
    PosLutStore readFailure(mKv);
    EXPECT_FALSE(readFailure.loadAtBoot(loaded.data(), loaded.size()));
    mKv.heal();

    // Act and assert — the 1-byte invalid record that a failed delete leaves
    mKv.values[PosLutStore::LUT_KEY] = {0U};
    PosLutStore wrongSize(mKv);
    EXPECT_FALSE(wrongSize.loadAtBoot(loaded.data(), loaded.size()));
}

TEST_F(PosLutStoreTest, FailedLutWriteOnAPassKeepsTheMarker)
{
    // Arrange
    PosLutStore boot(mKv);
    ASSERT_TRUE(boot.beginSweep());
    mKv.failWrite = true;

    // Act
    const bool committed = boot.commitPassed(mNewLut.data(), mNewLut.size());

    // Assert
    EXPECT_FALSE(committed);
    EXPECT_EQ(mKv.values.count(PosLutStore::SWEEP_MARKER_KEY), 1U);
}
