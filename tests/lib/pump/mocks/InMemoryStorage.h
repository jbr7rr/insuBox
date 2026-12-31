#ifndef IN_MEMORY_STORAGE_H
#define IN_MEMORY_STORAGE_H

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <optional>
#include <utils/IStorage.h>
#include <vector>
#include <zephyr/sys/crc.h>

class InMemoryStorage final : public IStorage
{
public:
    static constexpr size_t CRC_BYTES = sizeof(uint32_t);

    int init() override
    {
        if (mFailInit)
        {
            return -EIO;
        }
        return 0;
    }

    int write(uint32_t key, const void *data, size_t len) override
    {
        if (key > StorageKey::MAX_APP_KEY || data == nullptr || len == 0U || len > MAX_BLOB_BYTES)
        {
            return -EINVAL;
        }
        if (mFailNextWrite)
        {
            mFailNextWrite = false;
            return -EIO;
        }
        if (mFailAllWrites)
        {
            return -EIO;
        }

        const auto *bytes = static_cast<const uint8_t *>(data);
        std::vector<uint8_t> entry(len + CRC_BYTES);
        std::memcpy(entry.data(), bytes, len);
        const uint32_t crc = crc32_ieee(bytes, len);
        std::memcpy(entry.data() + len, &crc, CRC_BYTES);
        mStore[key] = std::move(entry);
        ++mWriteCount;
        mLastWriteBytes = len;
        if (mOnWrite)
        {
            mOnWrite(key);
        }
        return 0;
    }

    int read(uint32_t key, void *data, size_t maxLen, size_t &actualLen) override
    {
        actualLen = 0U;
        ++mReadCount;
        if (key > StorageKey::MAX_APP_KEY || data == nullptr || maxLen == 0U)
        {
            return -EINVAL;
        }
        if (mFailReadKey.has_value() && *mFailReadKey == key)
        {
            return mFailReadError;
        }

        const auto it = mStore.find(key);
        if (it == mStore.end())
        {
            return -ENOENT;
        }
        if (it->second.size() <= CRC_BYTES)
        {
            return -EILSEQ;
        }

        const size_t payloadLen = it->second.size() - CRC_BYTES;
        uint32_t storedCrc = 0U;
        std::memcpy(&storedCrc, it->second.data() + payloadLen, CRC_BYTES);
        const uint32_t computedCrc = crc32_ieee(it->second.data(), payloadLen);
        if (storedCrc != computedCrc)
        {
            return -EILSEQ;
        }
        if (payloadLen > maxLen)
        {
            return -ENOSPC;
        }

        std::memcpy(data, it->second.data(), payloadLen);
        actualLen = payloadLen;
        return 0;
    }

    int remove(uint32_t key) override
    {
        if (key > StorageKey::MAX_APP_KEY)
        {
            return -EINVAL;
        }
        mStore.erase(key);
        return 0;
    }

    /// Store payload with valid CRC (for testing ledger-level magic/version/semantic validation).
    void corruptKey(uint32_t key, const std::vector<uint8_t> &raw)
    {
        std::vector<uint8_t> entry(raw.size() + CRC_BYTES);
        if (!raw.empty())
        {
            std::memcpy(entry.data(), raw.data(), raw.size());
        }
        const uint32_t crc = crc32_ieee(raw.data(), raw.size());
        std::memcpy(entry.data() + raw.size(), &crc, CRC_BYTES);
        mStore[key] = std::move(entry);
    }

    /// Flip a bit in the raw stored bytes (including CRC trailer) to simulate flash bit-rot.
    void flipBit(uint32_t key, size_t byteOffset, uint8_t mask = 0x01U)
    {
        const auto it = mStore.find(key);
        if (it != mStore.end() && byteOffset < it->second.size())
        {
            it->second[byteOffset] ^= mask;
        }
    }

    void setFailInit(bool fail)
    {
        mFailInit = fail;
    }
    void setFailNextWrite(bool fail)
    {
        mFailNextWrite = fail;
    }
    void setFailAllWrites(bool fail)
    {
        mFailAllWrites = fail;
    }
    void setFailReadKey(uint32_t key, int err = -EIO)
    {
        mFailReadKey = key;
        mFailReadError = err;
    }
    void clearFailReadKey()
    {
        mFailReadKey.reset();
        mFailReadError = -EIO;
    }
    void setOnWrite(std::function<void(uint32_t)> cb)
    {
        mOnWrite = std::move(cb);
    }
    bool hasKey(uint32_t key) const
    {
        return mStore.find(key) != mStore.end();
    }
    void clear()
    {
        mStore.clear();
        mWriteCount = 0U;
        mReadCount = 0U;
        mLastWriteBytes = 0U;
        mFailReadKey.reset();
        mFailReadError = -EIO;
        mOnWrite = nullptr;
    }
    size_t getWriteCount() const
    {
        return mWriteCount;
    }
    size_t getReadCount() const
    {
        return mReadCount;
    }
    size_t getLastWriteBytes() const
    {
        return mLastWriteBytes;
    }

private:
    std::map<uint32_t, std::vector<uint8_t>> mStore;
    size_t mWriteCount{0U};
    size_t mReadCount{0U};
    size_t mLastWriteBytes{0U};
    bool mFailInit{false};
    bool mFailNextWrite{false};
    bool mFailAllWrites{false};
    std::optional<uint32_t> mFailReadKey;
    int mFailReadError{-EIO};
    std::function<void(uint32_t)> mOnWrite;
};

#endif // IN_MEMORY_STORAGE_H
