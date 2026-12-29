#ifndef ISTORAGE_H
#define ISTORAGE_H

#include <cstddef>

class IStorage
{
public:
    /**
     * @brief Maximum single blob size guaranteed to fit in a 4096-byte NVS sector with overhead.
     */
    static constexpr size_t MAX_BLOB_BYTES = 4000U;

    /**
     * @brief Virtual destructor.
     */
    virtual ~IStorage() = default;

    /**
     * @brief Initialize the underlying storage backend.
     *
     * @return 0 on success, or a negative `errno` on failure.
     */
    virtual int init() = 0;

    /**
     * @brief Persist a binary blob under a short key name (subtree-relative).
     *
     * @param key Subtree-relative key name.
     * @param data Pointer to binary payload to write.
     * @param len Payload length in bytes (must not exceed `MAX_BLOB_BYTES`).
     * @return 0 on success, or a negative `errno` on failure.
     */
    virtual int write(const char *key, const void *data, size_t len) = 0;

    /**
     * @brief Read a previously persisted binary blob.
     *
     * @param key Subtree-relative key name.
     * @param data Destination buffer.
     * @param maxLen Capacity of destination buffer in bytes.
     * @param actualLen Output parameter receiving bytes read on success.
     * @return 0 on success, `-ENOENT` if key does not exist, or another negative `errno` on failure.
     */
    virtual int read(const char *key, void *data, size_t maxLen, size_t &actualLen) = 0;

    /**
     * @brief Callback invoked for each stored key visited by `loadAll()`.
     *
     * @param key Subtree-relative key name.
     * @param readRc 0 on successful read, `-ENOSPC` if the stored blob exceeds @p scratchSize,
     *               or another negative `errno` on backend read failure.
     * @param data Pointer to the blob payload when @p readRc is 0, otherwise `nullptr`.
     * @param len Blob length in bytes when @p readRc is 0 (or stored length on `-ENOSPC`), otherwise 0.
     * @param ctx Caller-provided opaque context pointer.
     */
    using LoadAllCallback = void (*)(const char *key, int readRc, const void *data, size_t len, void *ctx);

    /**
     * @brief Delete a persisted key.
     *
     * @param key Subtree-relative key name to remove.
     * @return 0 on success (including if key was absent), or a negative `errno` on failure.
     */
    virtual int remove(const char *key) = 0;

    /**
     * @brief Scan all keys in this storage subtree in a single pass.
     *
     * @param cb Callback invoked once per stored key.
     * @param ctx Opaque context forwarded to @p cb.
     * @param scratch Caller-provided buffer used to read each blob without heap allocation.
     * @param scratchSize Capacity of @p scratch in bytes.
     * @return 0 on success, or a negative `errno` if the subtree scan itself failed.
     */
    virtual int loadAll(LoadAllCallback cb, void *ctx, void *scratch, size_t scratchSize) = 0;
};

#endif // ISTORAGE_H
