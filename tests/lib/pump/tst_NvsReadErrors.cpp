// Read errors in the real Zephyr settings/NVS backend. They need the Zephyr patch
// "settings-nvs-keep-entries-on-read-error" (see zephyr/patches.yml): run "west patch apply" if these tests fail.

#include <cerrno>
#include <cstring>
#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <pump/DeliveryLedger.h>
#include <pump/NvsStorage.h>
#include <string>
#include <vector>
#include <zephyr/kvss/nvs.h>
#include <zephyr/settings/settings.h>

#include <settings/settings_nvs.h>

extern "C" ssize_t __real_nvs_read(struct nvs_fs *fs, uint16_t id, void *data, size_t len);

namespace
{
    enum class FailedRead
    {
        NONE,
        NAME,
        VALUE,
        ENTRY_COUNT,
    };

    struct ReadError
    {
        FailedRead read{FailedRead::NONE};
        std::string name;
        int remaining{0};
        int injected{0};
    };

    ReadError readError;

    /// Whether this read is the one that has to fail.
    bool isTarget(struct nvs_fs *fs, uint16_t id)
    {
        if (readError.read == FailedRead::ENTRY_COUNT)
        {
            return id == NVS_NAMECNT_ID;
        }
        const bool isName = id > NVS_NAMECNT_ID && id < NVS_NAMECNT_ID + NVS_NAME_ID_OFFSET;
        const bool isValue = id > NVS_NAMECNT_ID + NVS_NAME_ID_OFFSET;
        if ((readError.read == FailedRead::NAME && !isName) || (readError.read == FailedRead::VALUE && !isValue))
        {
            return false;
        }
        char name[SETTINGS_MAX_NAME_LEN + 1] = {};
        const auto nameId = static_cast<uint16_t>(isValue ? id - NVS_NAME_ID_OFFSET : id);
        const ssize_t len = __real_nvs_read(fs, nameId, name, sizeof(name) - 1U);
        return len > 0 && readError.name == name;
    }

    /// Lets the next reads of one entry fail, like a temporary flash error.
    void failReads(FailedRead read, const std::string &name, int count = 1)
    {
        readError = ReadError{read, name, count, 0};
    }

    /// The simulated flash is small, so every test removes what it stored.
    void removeAll(const char *prefix)
    {
        NvsStorage storage(prefix);
        std::vector<std::string> keys;
        std::vector<uint8_t> scratch(IStorage::MAX_BLOB_BYTES);
        const auto collect = [](const char *key, int, const void *, size_t, void *ctx) {
            static_cast<std::vector<std::string> *>(ctx)->emplace_back(key);
        };
        ASSERT_EQ(storage.loadAll(collect, &keys, scratch.data(), scratch.size()), 0);
        for (const std::string &key : keys)
        {
            ASSERT_EQ(storage.remove(key.c_str()), 0);
        }
    }

    constexpr time_t NOW = 1700001000;

    void storeSettings(const char *prefix)
    {
        NvsStorage storage(prefix);
        DeliveryLedger ledger(storage);
        ASSERT_EQ(ledger.init(), 0);
        SafetyLimits limits{};
        limits.maxSingleBolusUnits = 2.0f;
        ASSERT_EQ(ledger.saveSafetyLimits(limits), 0);
        ASSERT_EQ(ledger.saveLatchedFaults(FaultLockoutFlags::OCCLUSION), 0);
        ASSERT_EQ(ledger.beginDelivery(DeliveryKind::BOLUS, 1.5f, 200.0f, NOW), 0);
        ASSERT_EQ(ledger.commitDelivery(1.5f, 198.5f, false, NOW), 0);
        ASSERT_EQ(ledger.appendLog(LedgerEventType::ALARM, 0.0f, 42U, NOW), 0);
    }

    void expectSettings(const DeliveryLedger &ledger)
    {
        EXPECT_EQ(ledger.getLatchedFaults(), FaultLockoutFlags::OCCLUSION);
        EXPECT_FLOAT_EQ(ledger.getSafetyLimits().maxSingleBolusUnits, 2.0f);
        EXPECT_NEAR(ledger.getDeliveredWithinWindow(NOW + 60, 3600), 1.5f, 1e-3f);
        LedgerLogEntry entry{};
        ASSERT_TRUE(ledger.getLogEntry(0U, entry));
        EXPECT_EQ(entry.units, 1.5f);
    }

    constexpr char PREFIX[] = "rderr";

    std::string fullKey(const char *key)
    {
        return std::string(PREFIX) + "/" + key;
    }

    class NvsReadErrorTest : public testing::Test
    {
    protected:
        void SetUp() override
        {
            removeAll(PREFIX);
        }
        void TearDown() override
        {
            readError = ReadError{};
            removeAll(PREFIX);
        }
    };
} // namespace

extern "C" ssize_t __wrap_nvs_read(struct nvs_fs *fs, uint16_t id, void *data, size_t len)
{
    if (readError.remaining > 0 && isTarget(fs, id))
    {
        --readError.remaining;
        ++readError.injected;
        return -EIO;
    }
    return __real_nvs_read(fs, id, data, len);
}

TEST_F(NvsReadErrorTest, ledger_Should_KeepAllData_When_OneReadFailsAtBoot)
{
    for (const FailedRead read : {FailedRead::VALUE, FailedRead::NAME})
    {
        for (const char *key : {"faults", "limits", "hist", "lg00"})
        {
            // Arrange
            SCOPED_TRACE(std::string(read == FailedRead::NAME ? "name of " : "value of ") + key);
            removeAll(PREFIX);
            storeSettings(PREFIX);
            failReads(read, fullKey(key));
            NvsStorage storage(PREFIX);
            DeliveryLedger ledger(storage);

            // Act and assert: the boot is blocked
            EXPECT_EQ(ledger.init(), -EIO);
            EXPECT_EQ(readError.injected, 1);
            EXPECT_FALSE(ledger.isDeliveredTotalValid());

            // Act and assert: the reset finds everything again
            EXPECT_EQ(ledger.resetCorruptedState(NOW + 60), 0);
            expectSettings(ledger);

            // Assert: also after a restart
            DeliveryLedger rebooted(storage);
            EXPECT_EQ(rebooted.init(), 0);
            expectSettings(rebooted);
        }
    }
}

TEST_F(NvsReadErrorTest, reset_Should_KeepTheDataAndTheBlock_When_TheReadErrorContinues)
{
    // Arrange
    storeSettings(PREFIX);
    failReads(FailedRead::VALUE, fullKey("faults"), 1000);
    NvsStorage storage(PREFIX);
    DeliveryLedger ledger(storage);
    ASSERT_EQ(ledger.init(), -EIO);

    // Act and assert
    EXPECT_NE(ledger.resetCorruptedState(NOW + 60), 0);
    EXPECT_EQ(ledger.saveLatchedFaults(FaultLockoutFlags::HARDWARE), -EIO);
    readError = ReadError{};
    EXPECT_EQ(ledger.resetCorruptedState(NOW + 60), 0);
    expectSettings(ledger);
}

TEST_F(NvsReadErrorTest, read_Should_ReportTheError_When_TheEntryIsNotMissing)
{
    // Arrange
    NvsStorage storage(PREFIX);
    const uint32_t value = 7U;
    ASSERT_EQ(storage.write("k", &value, sizeof(value)), 0);
    uint32_t loaded = 0U;
    size_t len = 0U;

    for (const FailedRead read : {FailedRead::VALUE, FailedRead::NAME})
    {
        // Act and assert
        failReads(read, fullKey("k"));
        EXPECT_EQ(storage.read("k", &loaded, sizeof(loaded), len), -EIO);
        EXPECT_EQ(storage.read("k", &loaded, sizeof(loaded), len), 0);
        EXPECT_EQ(loaded, value);
    }
    EXPECT_EQ(storage.read("missing", &loaded, sizeof(loaded), len), -ENOENT);
}

TEST_F(NvsReadErrorTest, write_Should_NotLeaveAnOldCopy_When_TheNameCannotBeRead)
{
    // Arrange
    NvsStorage storage(PREFIX);
    const uint32_t oldValue = 1U;
    const uint32_t newValue = 2U;
    ASSERT_EQ(storage.write("k", &oldValue, sizeof(oldValue)), 0);
    failReads(FailedRead::NAME, fullKey("k"));

    // Act and assert: nothing is written, so the caller can try again
    EXPECT_EQ(storage.write("k", &newValue, sizeof(newValue)), -EIO);
    ASSERT_EQ(storage.write("k", &newValue, sizeof(newValue)), 0);

    // Assert: exactly one copy, the new one
    int copies = 0;
    const auto count = [](const char *, int, const void *, size_t, void *ctx) { ++*static_cast<int *>(ctx); };
    uint32_t scratch = 0U;
    ASSERT_EQ(storage.loadAll(count, &copies, &scratch, sizeof(scratch)), 0);
    EXPECT_EQ(copies, 1);
    EXPECT_EQ(scratch, newValue);
}

TEST_F(NvsReadErrorTest, backend_Should_NotStartEmpty_When_TheEntryCountCannotBeRead)
{
    // Arrange: a second mount of the same flash area, like a restart
    NvsStorage storage(PREFIX);
    const uint32_t value = 1U;
    ASSERT_EQ(storage.write("k", &value, sizeof(value)), 0);
    void *mounted = nullptr;
    ASSERT_EQ(settings_storage_get(&mounted), 0);
    const auto *fs = static_cast<const struct nvs_fs *>(mounted);
    static struct settings_nvs restarted;
    restarted.cf_nvs.sector_size = fs->sector_size;
    restarted.cf_nvs.sector_count = fs->sector_count;
    restarted.cf_nvs.offset = fs->offset;
    restarted.flash_dev = fs->flash_device;

    // Act and assert
    failReads(FailedRead::ENTRY_COUNT, "");
    EXPECT_EQ(settings_nvs_backend_init(&restarted), -EIO);
    EXPECT_EQ(settings_nvs_backend_init(&restarted), 0);
    EXPECT_GT(restarted.last_name_id, NVS_NAMECNT_ID);
}
