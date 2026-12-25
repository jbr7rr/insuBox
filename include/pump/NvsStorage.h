#ifndef NVS_STORAGE_H
#define NVS_STORAGE_H

#include <pump/IStorage.h>

class NvsStorage final : public IStorage
{
public:
    static constexpr size_t MAX_PREFIX_LEN = 8U;
    static constexpr size_t MAX_KEY_LEN = 24U;
    static constexpr size_t MAX_FULL_KEY_LEN = MAX_PREFIX_LEN + 1U + MAX_KEY_LEN + 1U;

    explicit NvsStorage(const char *subtreePrefix = "ibd");

    int init() override;
    int write(const char *key, const void *data, size_t len) override;
    int read(const char *key, void *data, size_t maxLen, size_t &actualLen) override;
    int remove(const char *key) override;

private:
    bool buildFullKey(const char *key, char *outBuf, size_t outBufSize) const;

    char mPrefix[MAX_PREFIX_LEN + 1U];
    bool mInitialized{false};
};

#endif // NVS_STORAGE_H
