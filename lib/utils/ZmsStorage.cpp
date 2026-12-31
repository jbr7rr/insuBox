#include <utils/ZmsStorage.h>

#include <cerrno>
#include <cstring>
#include <zephyr/kvss/zms.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/crc.h>

#define LOG_LEVEL LOG_LEVEL_WRN
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_zms_storage);

ZmsStorage &ZmsStorage::getDefault()
{
    static ZmsStorage instance;
    return instance;
}

ZmsStorage::ZmsStorage()
{
    k_mutex_init(&mMutex);
}

int ZmsStorage::init()
{
    k_mutex_lock(&mMutex, K_FOREVER);
    const int rc = ensureInitialized();
    k_mutex_unlock(&mMutex);
    return rc;
}

int ZmsStorage::ensureInitialized()
{
    if (mFs != nullptr)
    {
        return 0;
    }

    const int subsysRc = settings_subsys_init();
    if (subsysRc != 0)
    {
        LOG_ERR("settings_subsys_init failed: %d", subsysRc);
        return subsysRc;
    }

    void *rawStorage = nullptr;
    const int storageRc = settings_storage_get(&rawStorage);
    if (storageRc != 0 || rawStorage == nullptr)
    {
        LOG_ERR("settings_storage_get failed: %d", storageRc);
        return (storageRc != 0) ? storageRc : -ENODEV;
    }

    mFs = static_cast<struct zms_fs *>(rawStorage);
    return 0;
}

int ZmsStorage::write(uint32_t key, const void *data, size_t len)
{
    if (key > StorageKey::MAX_APP_KEY || data == nullptr || len == 0U || len > MAX_BLOB_BYTES)
    {
        LOG_ERR("Invalid ZMS write arguments (key=0x%x len=%zu)", static_cast<unsigned>(key), len);
        return -EINVAL;
    }

    k_mutex_lock(&mMutex, K_FOREVER);
    const int initRc = ensureInitialized();
    if (initRc != 0)
    {
        k_mutex_unlock(&mMutex);
        return initRc;
    }

    std::memcpy(mBuf, data, len);
    const uint32_t crc = crc32_ieee(mBuf, len);
    std::memcpy(mBuf + len, &crc, CRC_BYTES);

    const ssize_t rc = zms_write(mFs, key, mBuf, len + CRC_BYTES);
    k_mutex_unlock(&mMutex);

    if (rc < 0)
    {
        LOG_ERR("zms_write(0x%x) failed: %zd", static_cast<unsigned>(key), rc);
        return static_cast<int>(rc);
    }
    return 0;
}

int ZmsStorage::read(uint32_t key, void *data, size_t maxLen, size_t &actualLen)
{
    actualLen = 0U;
    if (key > StorageKey::MAX_APP_KEY || data == nullptr || maxLen == 0U || maxLen > MAX_BLOB_BYTES)
    {
        LOG_ERR("Invalid ZMS read arguments (key=0x%x maxLen=%zu)", static_cast<unsigned>(key), maxLen);
        return -EINVAL;
    }

    k_mutex_lock(&mMutex, K_FOREVER);
    const int initRc = ensureInitialized();
    if (initRc != 0)
    {
        k_mutex_unlock(&mMutex);
        return initRc;
    }

    const ssize_t rc = zms_read(mFs, key, mBuf, sizeof(mBuf));
    if (rc < 0)
    {
        k_mutex_unlock(&mMutex);
        if (rc != -ENOENT)
        {
            LOG_ERR("zms_read(0x%x) failed: %zd", static_cast<unsigned>(key), rc);
        }
        return static_cast<int>(rc);
    }

    const size_t storedBytes = static_cast<size_t>(rc);
    if (storedBytes > sizeof(mBuf))
    {
        k_mutex_unlock(&mMutex);
        LOG_ERR("ZMS entry 0x%x exceeds buffer (%zu > %zu)", static_cast<unsigned>(key), storedBytes, sizeof(mBuf));
        return -ENOSPC;
    }
    if (storedBytes <= CRC_BYTES)
    {
        k_mutex_unlock(&mMutex);
        LOG_ERR("ZMS entry 0x%x truncated (%zu bytes)", static_cast<unsigned>(key), storedBytes);
        return -EILSEQ;
    }

    const size_t payloadLen = storedBytes - CRC_BYTES;
    uint32_t storedCrc = 0U;
    std::memcpy(&storedCrc, mBuf + payloadLen, CRC_BYTES);
    const uint32_t computedCrc = crc32_ieee(mBuf, payloadLen);
    if (storedCrc != computedCrc)
    {
        k_mutex_unlock(&mMutex);
        LOG_ERR("CRC mismatch on ZMS entry 0x%x (stored=0x%08x computed=0x%08x)", static_cast<unsigned>(key),
                static_cast<unsigned>(storedCrc), static_cast<unsigned>(computedCrc));
        return -EILSEQ;
    }

    if (payloadLen > maxLen)
    {
        k_mutex_unlock(&mMutex);
        LOG_ERR("ZMS entry 0x%x payload (%zu) exceeds caller buffer (%zu)", static_cast<unsigned>(key), payloadLen,
                maxLen);
        return -ENOSPC;
    }

    std::memcpy(data, mBuf, payloadLen);
    k_mutex_unlock(&mMutex);
    actualLen = payloadLen;
    return 0;
}

int ZmsStorage::remove(uint32_t key)
{
    if (key > StorageKey::MAX_APP_KEY)
    {
        LOG_ERR("Invalid ZMS delete key 0x%x", static_cast<unsigned>(key));
        return -EINVAL;
    }

    k_mutex_lock(&mMutex, K_FOREVER);
    const int initRc = ensureInitialized();
    if (initRc != 0)
    {
        k_mutex_unlock(&mMutex);
        return initRc;
    }

    const int rc = zms_delete(mFs, key);
    k_mutex_unlock(&mMutex);

    if (rc != 0 && rc != -ENOENT)
    {
        LOG_ERR("zms_delete(0x%x) failed: %d", static_cast<unsigned>(key), rc);
        return rc;
    }
    return 0;
}
