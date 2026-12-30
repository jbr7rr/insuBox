#include <pump/insubox/posSensor/PosLutStore.h>

#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_pos_lut_store, CONFIG_LOG_DEFAULT_LEVEL);

namespace
{
    constexpr uint8_t SWEEP_MARKER_VALUE = 1U;
    constexpr uint8_t INVALID_LUT_RECORD = 0U;
} // namespace

PosLutStore::PosLutStore(ILutKeyValueStore &kv) : mKv(kv) {}

bool PosLutStore::loadAtBoot(uint8_t *buf, size_t len)
{
    if (buf == nullptr || len == 0U)
    {
        LOG_ERR("Invalid LUT buffer");
        return false;
    }

    uint8_t marker = 0U;
    const int markerLen = mKv.read(SWEEP_MARKER_KEY, &marker, sizeof(marker));
    if (markerLen != 0)
    {
        // Stored marker: the last sweep never passed or was stopped. A read error cannot rule that out.
        mBlocked = true;
        LOG_WRN("Saved position LUT blocked by an unresolved calibration sweep (%d); recalibration required",
                markerLen);
        return false;
    }

    const int lutLen = mKv.read(LUT_KEY, buf, len);
    if (lutLen < 0)
    {
        LOG_ERR("Failed to read saved position LUT: %d", lutLen);
        return false;
    }
    if (lutLen == 0)
    {
        return false;
    }
    if (static_cast<size_t>(lutLen) != len)
    {
        LOG_WRN("Ignoring saved position LUT with size %d (expected %zu); recalibration required", lutLen, len);
        return false;
    }
    return true;
}

bool PosLutStore::beginSweep()
{
    const int err = mKv.write(SWEEP_MARKER_KEY, &SWEEP_MARKER_VALUE, sizeof(SWEEP_MARKER_VALUE));
    if (err < 0)
    {
        LOG_ERR("Failed to save calibration sweep marker: %d", err);
        return false;
    }
    return true;
}

LutRestoreResult PosLutStore::restoreAfterStop(uint8_t *buf, size_t len)
{
    if (buf == nullptr || len == 0U)
    {
        LOG_ERR("Invalid LUT buffer");
        return LutRestoreResult::NO_TRUSTED_LUT;
    }
    if (mBlocked)
    {
        // The saved LUT was rejected (or never resolved since boot): the marker stays until a sweep passes.
        LOG_WRN("Saved position LUT is blocked; not restoring it");
        return LutRestoreResult::NO_TRUSTED_LUT;
    }

    const int eraseErr = mKv.erase(SWEEP_MARKER_KEY);
    if (eraseErr < 0)
    {
        LOG_ERR("Failed to remove calibration sweep marker: %d", eraseErr);
        return LutRestoreResult::STORAGE_ERROR;
    }

    const int lutLen = mKv.read(LUT_KEY, buf, len);
    if (lutLen < 0)
    {
        LOG_ERR("Failed to read saved position LUT: %d", lutLen);
        return LutRestoreResult::STORAGE_ERROR;
    }
    return (static_cast<size_t>(lutLen) == len) ? LutRestoreResult::RESTORED : LutRestoreResult::NO_TRUSTED_LUT;
}

bool PosLutStore::commitPassed(const uint8_t *data, size_t len)
{
    if (data == nullptr || len == 0U)
    {
        LOG_ERR("Invalid LUT data");
        return false;
    }

    const int saveErr = mKv.write(LUT_KEY, data, len);
    if (saveErr < 0)
    {
        LOG_ERR("Failed to save position LUT: %d", saveErr);
        return false;
    }
    mBlocked = false;

    const int eraseErr = mKv.erase(SWEEP_MARKER_KEY);
    if (eraseErr < 0)
    {
        LOG_ERR("Failed to remove calibration sweep marker: %d; the new LUT is blocked at the next boot", eraseErr);
    }
    return true;
}

bool PosLutStore::rejectSaved()
{
    mBlocked = true;
    const int err = mKv.erase(LUT_KEY);
    if (err >= 0)
    {
        return true;
    }

    LOG_ERR("Failed to delete saved position LUT: %d", err);
    // The sweep marker already blocks it at boot. Also try a record of the wrong size, which boot ignores.
    const int saveErr = mKv.write(LUT_KEY, &INVALID_LUT_RECORD, sizeof(INVALID_LUT_RECORD));
    if (saveErr < 0)
    {
        LOG_ERR("Failed to overwrite saved position LUT: %d", saveErr);
    }
    return false;
}

bool PosLutStore::isSavedLutBlocked() const
{
    return mBlocked;
}
