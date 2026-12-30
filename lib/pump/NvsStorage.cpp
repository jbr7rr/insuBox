#include <pump/NvsStorage.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <zephyr/settings/settings.h>

#define LOG_LEVEL LOG_LEVEL_WRN
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_nvs_storage);

namespace
{
    struct ReadContext
    {
        const char *targetKey;
        void *dest;
        size_t maxLen;
        size_t actualLen;
        bool found;
        int error;
    };

    int settingsLoadDirectCb(const char *key, size_t len, settings_read_cb readCb, void *cbArg, void *param)
    {
        if (key == nullptr || param == nullptr || readCb == nullptr)
        {
            return -EINVAL;
        }

        auto *ctx = static_cast<ReadContext *>(param);
        if (std::strcmp(key, ctx->targetKey) != 0)
        {
            return 0;
        }

        if (len > ctx->maxLen)
        {
            ctx->error = -ENOSPC;
            return -ENOSPC;
        }

        const ssize_t rc = readCb(cbArg, ctx->dest, len);
        if (rc < 0 || static_cast<size_t>(rc) != len)
        {
            ctx->error = (rc < 0) ? static_cast<int>(rc) : -EIO;
            return ctx->error;
        }

        ctx->actualLen = len;
        ctx->found = true;
        return 0;
    }
    struct LoadAllContext
    {
        IStorage::LoadAllCallback cb;
        void *userCtx;
        void *scratch;
        size_t scratchSize;
    };

    int settingsLoadAllCb(const char *key, size_t len, settings_read_cb readCb, void *cbArg, void *param)
    {
        if (key == nullptr || param == nullptr || readCb == nullptr)
        {
            return 0;
        }

        auto *ctx = static_cast<LoadAllContext *>(param);
        if (len > ctx->scratchSize)
        {
            ctx->cb(key, -ENOSPC, nullptr, len, ctx->userCtx);
            return 0;
        }

        const ssize_t rc = readCb(cbArg, ctx->scratch, len);
        if (rc < 0 || static_cast<size_t>(rc) != len)
        {
            const int err = (rc < 0) ? static_cast<int>(rc) : -EIO;
            ctx->cb(key, err, nullptr, 0U, ctx->userCtx);
            return 0;
        }

        ctx->cb(key, 0, ctx->scratch, len, ctx->userCtx);
        return 0;
    }
} // namespace

NvsStorage::NvsStorage(const char *subtreePrefix)
{
    std::memset(mPrefix, 0, sizeof(mPrefix));
    if (subtreePrefix == nullptr || subtreePrefix[0] == '\0')
    {
        std::strncpy(mPrefix, "ibd", MAX_PREFIX_LEN);
        return;
    }

    std::strncpy(mPrefix, subtreePrefix, MAX_PREFIX_LEN);
    mPrefix[MAX_PREFIX_LEN] = '\0';
}

int NvsStorage::init()
{
    const int rc = settings_subsys_init();
    if (rc != 0)
    {
        LOG_ERR("settings_subsys_init failed: %d", rc);
        return rc;
    }

    mInitialized = true;
    return 0;
}

bool NvsStorage::buildFullKey(const char *key, char *outBuf, size_t outBufSize) const
{
    if (key == nullptr || key[0] == '\0' || outBuf == nullptr || outBufSize == 0U)
    {
        return false;
    }

    const size_t keyLen = std::strlen(key);
    if (keyLen > MAX_KEY_LEN)
    {
        return false;
    }

    const int written = std::snprintf(outBuf, outBufSize, "%s/%s", mPrefix, key);
    if (written <= 0 || static_cast<size_t>(written) >= outBufSize)
    {
        return false;
    }

    return true;
}

int NvsStorage::write(const char *key, const void *data, size_t len)
{
    if (data == nullptr || len == 0U || len > MAX_BLOB_BYTES)
    {
        LOG_ERR("Invalid NVS write arguments (len=%zu)", len);
        return -EINVAL;
    }

    char fullKey[MAX_FULL_KEY_LEN] = {};
    if (!buildFullKey(key, fullKey, sizeof(fullKey)))
    {
        LOG_ERR("Invalid NVS key");
        return -EINVAL;
    }

    if (!mInitialized)
    {
        const int initRc = init();
        if (initRc != 0)
        {
            return initRc;
        }
    }

    const int rc = settings_save_one(fullKey, data, len);
    if (rc != 0)
    {
        LOG_ERR("settings_save_one(%s) failed: %d", fullKey, rc);
    }
    return rc;
}

int NvsStorage::read(const char *key, void *data, size_t maxLen, size_t &actualLen)
{
    actualLen = 0U;
    if (key == nullptr || key[0] == '\0' || data == nullptr || maxLen == 0U)
    {
        LOG_ERR("Invalid NVS read arguments");
        return -EINVAL;
    }

    if (std::strlen(key) > MAX_KEY_LEN)
    {
        LOG_ERR("NVS key exceeds max length");
        return -EINVAL;
    }

    if (!mInitialized)
    {
        const int initRc = init();
        if (initRc != 0)
        {
            return initRc;
        }
    }

    ReadContext ctx = {
        .targetKey = key,
        .dest = data,
        .maxLen = maxLen,
        .actualLen = 0U,
        .found = false,
        .error = 0,
    };

    const int rc = settings_load_subtree_direct(mPrefix, settingsLoadDirectCb, &ctx);
    if (ctx.error != 0)
    {
        return ctx.error;
    }
    if (!ctx.found)
    {
        // After a read error the entry can still be in flash
        return (rc != 0) ? rc : -ENOENT;
    }

    actualLen = ctx.actualLen;
    return 0;
}

int NvsStorage::remove(const char *key)
{
    char fullKey[MAX_FULL_KEY_LEN] = {};
    if (!buildFullKey(key, fullKey, sizeof(fullKey)))
    {
        LOG_ERR("Invalid NVS delete key");
        return -EINVAL;
    }

    if (!mInitialized)
    {
        const int initRc = init();
        if (initRc != 0)
        {
            return initRc;
        }
    }

    const int rc = settings_delete(fullKey);
    if (rc != 0 && rc != -ENOENT)
    {
        LOG_ERR("settings_delete(%s) failed: %d", fullKey, rc);
        return rc;
    }
    return 0;
}

int NvsStorage::loadAll(LoadAllCallback cb, void *ctx, void *scratch, size_t scratchSize)
{
    if (cb == nullptr || scratch == nullptr || scratchSize == 0U)
    {
        LOG_ERR("Invalid NVS loadAll arguments");
        return -EINVAL;
    }

    if (!mInitialized)
    {
        const int initRc = init();
        if (initRc != 0)
        {
            return initRc;
        }
    }

    LoadAllContext loadCtx = {
        .cb = cb,
        .userCtx = ctx,
        .scratch = scratch,
        .scratchSize = scratchSize,
    };

    return settings_load_subtree_direct(mPrefix, settingsLoadAllCb, &loadCtx);
}
