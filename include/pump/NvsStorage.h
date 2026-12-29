#ifndef NVS_STORAGE_H
#define NVS_STORAGE_H

#include <pump/IStorage.h>

/**
 * @brief Zephyr Settings / NVS implementation of `IStorage`.
 */
class NvsStorage final : public IStorage
{
public:
    static constexpr size_t MAX_PREFIX_LEN = 8U;
    static constexpr size_t MAX_KEY_LEN = 24U;
    static constexpr size_t MAX_FULL_KEY_LEN = MAX_PREFIX_LEN + 1U + MAX_KEY_LEN + 1U;

    /**
     * @brief Construct an NvsStorage scoped to the given Zephyr settings subtree prefix.
     *
     * @param subtreePrefix Short settings subtree name (defaults to `"ibd"`).
     */
    explicit NvsStorage(const char *subtreePrefix = "ibd");

    /**
     * @brief Initialize the Zephyr settings subsystem.
     *
     * @return 0 on success, or a negative `errno` on failure.
     */
    int init() override;

    /**
     * @brief Persist a binary blob under `<subtreePrefix>/<key>`.
     *
     * @param key Subtree-relative key name.
     * @param data Pointer to binary payload.
     * @param len Payload length in bytes.
     * @return 0 on success, or a negative `errno` on failure.
     */
    int write(const char *key, const void *data, size_t len) override;

    /**
     * @brief Load a binary blob from `<subtreePrefix>/<key>`.
     *
     * @param key Subtree-relative key name.
     * @param data Destination buffer.
     * @param maxLen Capacity of @p data in bytes.
     * @param actualLen Output parameter receiving bytes read.
     * @return 0 on success, `-ENOENT` if absent, or another negative `errno` on failure.
     */
    int read(const char *key, void *data, size_t maxLen, size_t &actualLen) override;

    /**
     * @brief Delete `<subtreePrefix>/<key>` from Zephyr settings.
     *
     * @param key Subtree-relative key name.
     * @return 0 on success, or a negative `errno` on failure.
     */
    int remove(const char *key) override;

    /**
     * @brief Scan all keys under `<subtreePrefix>` in a single `settings_load_subtree_direct()` pass.
     *
     * @param cb Callback invoked once per stored key.
     * @param ctx Opaque context forwarded to @p cb.
     * @param scratch Caller-provided buffer used to read each blob.
     * @param scratchSize Capacity of @p scratch in bytes.
     * @return 0 on success, or a negative `errno` on failure.
     */
    int loadAll(LoadAllCallback cb, void *ctx, void *scratch, size_t scratchSize) override;

private:
    bool buildFullKey(const char *key, char *outBuf, size_t outBufSize) const;

    char mPrefix[MAX_PREFIX_LEN + 1U];
    bool mInitialized{false};
};

#endif // NVS_STORAGE_H
