#ifndef UTILS_ZMS_STORAGE_H
#define UTILS_ZMS_STORAGE_H

#include <cstddef>
#include <cstdint>
#include <utils/IStorage.h>
#include <utils/mutex.h>

struct zms_fs;

/**
 * @brief Zephyr ZMS implementation of `IStorage` with per-entry CRC-32 integrity checks.
 *
 * Shares the ZMS filesystem mounted by Zephyr `settings_zms` on `storage_partition`.
 * All application keys must be `<= StorageKey::MAX_APP_KEY` (`< 0x80000000`) so they
 * remain disjoint from `settings_zms` hashed keys (`>= 0x80000000`).
 */
class ZmsStorage final : public IStorage
{
public:
    static constexpr size_t CRC_BYTES = sizeof(uint32_t);

    /**
     * @brief Return the process-wide default `ZmsStorage` instance.
     *
     * @return Reference to the shared `ZmsStorage` singleton.
     */
    static ZmsStorage &getDefault();

    /**
     * @brief Construct a `ZmsStorage` instance.
     */
    ZmsStorage() = default;

    /**
     * @brief Initialize Zephyr settings and obtain the shared `zms_fs` handle.
     *
     * @return 0 on success, or a negative `errno` on failure.
     */
    int init() override;

    /**
     * @brief Append a 4-byte IEEE CRC-32 trailer and write the entry to ZMS.
     *
     * @param key Numeric storage key (`<= StorageKey::MAX_APP_KEY`).
     * @param data Pointer to binary payload.
     * @param len Payload length in bytes (`1..MAX_BLOB_BYTES`).
     * @return 0 on success, or a negative `errno` on failure.
     */
    int write(uint32_t key, const void *data, size_t len) override;

    /**
     * @brief Read an entry from ZMS and verify its 4-byte IEEE CRC-32 trailer.
     *
     * @param key Numeric storage key (`<= StorageKey::MAX_APP_KEY`).
     * @param data Destination buffer.
     * @param maxLen Capacity of @p data in bytes.
     * @param actualLen Output parameter receiving payload bytes read on success.
     * @return 0 on success, `-ENOENT` if absent, `-EILSEQ` on CRC mismatch or truncation,
     *         `-ENOSPC` if stored payload exceeds @p maxLen, or another negative `errno` on I/O failure.
     */
    int read(uint32_t key, void *data, size_t maxLen, size_t &actualLen) override;

    /**
     * @brief Delete an entry from ZMS.
     *
     * @param key Numeric storage key (`<= StorageKey::MAX_APP_KEY`).
     * @return 0 on success (including if absent), or a negative `errno` on failure.
     */
    int remove(uint32_t key) override;

private:
    int ensureInitialized();

    struct zms_fs *mFs{nullptr};
    utils::mutex mMutex;
    alignas(8) uint8_t mBuf[MAX_BLOB_BYTES + CRC_BYTES]{};
};

#endif // UTILS_ZMS_STORAGE_H
