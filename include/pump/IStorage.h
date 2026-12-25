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

    virtual ~IStorage() = default;

    /**
     * @brief Initialize the underlying storage backend.
     * @return 0 on success, negative errno on failure.
     */
    virtual int init() = 0;

    /**
     * @brief Persist a binary blob under a short key name (subtree-relative).
     * @return 0 on success, negative errno on failure.
     */
    virtual int write(const char *key, const void *data, size_t len) = 0;

    /**
     * @brief Read a previously persisted binary blob.
     * @param key Subtree-relative key name.
     * @param data Destination buffer.
     * @param maxLen Capacity of destination buffer in bytes.
     * @param actualLen Output parameter receiving bytes read on success.
     * @return 0 on success, -ENOENT if key does not exist, other negative errno on failure.
     */
    virtual int read(const char *key, void *data, size_t maxLen, size_t &actualLen) = 0;

    /**
     * @brief Delete a persisted key.
     * @return 0 on success (including if key was absent), negative errno on failure.
     */
    virtual int remove(const char *key) = 0;
};

#endif // ISTORAGE_H
