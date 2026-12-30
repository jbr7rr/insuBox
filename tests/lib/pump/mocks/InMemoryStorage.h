#ifndef IN_MEMORY_STORAGE_H
#define IN_MEMORY_STORAGE_H

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <pump/IStorage.h>
#include <string>
#include <vector>

class InMemoryStorage final : public IStorage
{
public:
    int init() override
    {
        if (mFailInit)
        {
            return -EIO;
        }
        return 0;
    }

    int write(const char *key, const void *data, size_t len) override
    {
        if (key == nullptr || data == nullptr || len == 0U || len > MAX_BLOB_BYTES)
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
        mStore[std::string(key)] = std::vector<uint8_t>(bytes, bytes + len);
        ++mWriteCount;
        mLastWriteBytes = len;
        if (mOnWrite)
        {
            mOnWrite(std::string(key));
        }
        return 0;
    }

    int read(const char *key, void *data, size_t maxLen, size_t &actualLen) override
    {
        actualLen = 0U;
        ++mReadCount;
        if (key == nullptr || data == nullptr || maxLen == 0U)
        {
            return -EINVAL;
        }
        if (!mFailReadKey.empty() && mFailReadKey == key)
        {
            return -EIO;
        }

        const auto it = mStore.find(std::string(key));
        if (it == mStore.end())
        {
            return -ENOENT;
        }
        if (it->second.size() > maxLen)
        {
            return -ENOSPC;
        }

        std::memcpy(data, it->second.data(), it->second.size());
        actualLen = it->second.size();
        return 0;
    }

    int remove(const char *key) override
    {
        if (key == nullptr)
        {
            return -EINVAL;
        }
        mStore.erase(std::string(key));
        return 0;
    }

    int loadAll(LoadAllCallback cb, void *ctx, void *scratch, size_t scratchSize) override
    {
        if (cb == nullptr || scratch == nullptr || scratchSize == 0U)
        {
            return -EINVAL;
        }
        ++mLoadAllCount;
        if (mFailLoadAll)
        {
            return -EIO;
        }
        bool failKeyDelivered = false;
        for (const auto &entry : mStore)
        {
            if (!mFailReadKey.empty() && mFailReadKey == entry.first)
            {
                failKeyDelivered = true;
                cb(entry.first.c_str(), -EIO, nullptr, 0U, ctx);
                continue;
            }
            if (entry.second.size() > scratchSize)
            {
                cb(entry.first.c_str(), -ENOSPC, nullptr, entry.second.size(), ctx);
                continue;
            }
            std::memcpy(scratch, entry.second.data(), entry.second.size());
            cb(entry.first.c_str(), 0, scratch, entry.second.size(), ctx);
        }
        if (!mFailReadKey.empty() && !failKeyDelivered)
        {
            cb(mFailReadKey.c_str(), -EIO, nullptr, 0U, ctx);
        }
        return 0;
    }

    void corruptKey(const char *key, const std::vector<uint8_t> &raw)
    {
        mStore[std::string(key)] = raw;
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
    void setFailLoadAll(bool fail)
    {
        mFailLoadAll = fail;
    }
    void setFailReadKey(const std::string &key)
    {
        mFailReadKey = key;
    }
    void setOnWrite(std::function<void(const std::string &)> cb)
    {
        mOnWrite = std::move(cb);
    }
    bool hasKey(const char *key) const
    {
        return (key != nullptr) && (mStore.find(std::string(key)) != mStore.end());
    }
    void clear()
    {
        mStore.clear();
        mWriteCount = 0U;
        mReadCount = 0U;
        mLoadAllCount = 0U;
        mLastWriteBytes = 0U;
        mFailReadKey.clear();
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
    size_t getLoadAllCount() const
    {
        return mLoadAllCount;
    }
    size_t getLastWriteBytes() const
    {
        return mLastWriteBytes;
    }

private:
    std::map<std::string, std::vector<uint8_t>> mStore;
    size_t mWriteCount{0U};
    size_t mReadCount{0U};
    size_t mLoadAllCount{0U};
    size_t mLastWriteBytes{0U};
    bool mFailInit{false};
    bool mFailLoadAll{false};
    bool mFailNextWrite{false};
    bool mFailAllWrites{false};
    std::string mFailReadKey;
    std::function<void(const std::string &)> mOnWrite;
};

#endif // IN_MEMORY_STORAGE_H
