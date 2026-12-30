#include <pump/insubox/posSensor/PosSensor.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <array>
#include <cstring>

LOG_MODULE_REGISTER(PosSensor, LOG_LEVEL_DBG);

namespace
{
    /// `ILutKeyValueStore` on Zephyr settings. Reads one exact key with `settings_load_subtree_direct()`.
    class SettingsLutKeyValueStore : public ILutKeyValueStore
    {
    public:
        int read(const char *key, uint8_t *buf, size_t bufLen) override
        {
            if (key == nullptr || buf == nullptr)
            {
                return -EINVAL;
            }
            ReadContext ctx{buf, bufLen, 0};
            const int err = settings_load_subtree_direct(key, directLoader, &ctx);
            return (err < 0) ? err : ctx.result;
        }

        int write(const char *key, const uint8_t *data, size_t len) override
        {
            if (key == nullptr || data == nullptr)
            {
                return -EINVAL;
            }
            return settings_save_one(key, data, len);
        }

        int erase(const char *key) override
        {
            if (key == nullptr)
            {
                return -EINVAL;
            }
            const int err = settings_delete(key);
            return (err == -ENOENT) ? 0 : err;
        }

    private:
        struct ReadContext
        {
            uint8_t *buf;
            size_t bufLen;
            int result; ///< Stored length, 0 if absent, or negative errno.
        };

        static int directLoader(const char *name, size_t len, settings_read_cb read_cb, void *cb_arg, void *param)
        {
            auto *ctx = static_cast<ReadContext *>(param);
            const char *next = nullptr;
            if (ctx == nullptr || read_cb == nullptr || settings_name_next(name, &next) != 0 || next != nullptr)
            {
                return 0; // Not the exact key
            }
            if (len == 0U)
            {
                ctx->result = 0; // Deleted
                return 0;
            }
            const size_t toRead = (len < ctx->bufLen) ? len : ctx->bufLen;
            const ssize_t got = read_cb(cb_arg, ctx->buf, toRead);
            if (got < 0 || static_cast<size_t>(got) != toRead)
            {
                ctx->result = (got < 0) ? static_cast<int>(got) : -EIO;
                return 0;
            }
            ctx->result = static_cast<int>(len);
            return 0;
        }
    };

    SettingsLutKeyValueStore sSettingsLutKeyValueStore;
    std::array<uint8_t, PosSensor::PACKED_LUT_BYTES> sPackedLutBuf = {}; ///< Shared: only one user at a time.

#ifdef CONFIG_IB_DEBUG_RELAX_CALIBRATION_JITTER
    constexpr float CAL_JITTER_LIMIT_PCT = PosSensorMath::BENCH_CALIBRATION_P95_JITTER_PCT;
#else
    constexpr float CAL_JITTER_LIMIT_PCT = PosSensorMath::MAX_CALIBRATION_P95_JITTER_PCT;
#endif
} // namespace

PosSensor::PosSensor() : mLutStore(sSettingsLutKeyValueStore)
{
#ifdef CONFIG_IB_DEBUG_RELAX_CALIBRATION_JITTER
    LOG_WRN("DEBUG BUILD: calibration jitter limit relaxed to %.0f%% (BENCH ONLY)",
            static_cast<double>(CAL_JITTER_LIMIT_PCT));
#endif

    for (size_t i = 0; i < SENSOR_COUNT; ++i)
    {
        if (!device_is_ready(mSensors[i]))
        {
            LOG_ERR("Position sensor %zu is not ready", i);
        }
    }

    settings_subsys_init();
    (void)loadSavedLUT();
}

bool PosSensor::loadSavedLUT()
{
    mLUTReady = false;
    if (!mLutStore.loadAtBoot(sPackedLutBuf.data(), sPackedLutBuf.size()))
    {
        return false;
    }
    mLUTReady = applyPackedLUT(sPackedLutBuf.data(), sPackedLutBuf.size());
    return mLUTReady;
}

bool PosSensor::beginCalibration()
{
    return mLutStore.beginSweep();
}

LutRestoreResult PosSensor::restoreSavedLUT()
{
    mLUTReady = false;
    const LutRestoreResult result = mLutStore.restoreAfterStop(sPackedLutBuf.data(), sPackedLutBuf.size());
    if (result != LutRestoreResult::RESTORED)
    {
        LOG_WRN("No trusted saved position LUT to restore (%u); recalibration required", static_cast<unsigned>(result));
        return result;
    }
    mLUTReady = applyPackedLUT(sPackedLutBuf.data(), sPackedLutBuf.size());
    return mLUTReady ? LutRestoreResult::RESTORED : LutRestoreResult::NO_TRUSTED_LUT;
}

bool PosSensor::clearLUT()
{
    mLUTReady = false;
    const bool deleted = mLutStore.rejectSaved();
    LOG_WRN("Position sensor calibration cleared; recalibration required");
    return deleted;
}

PosSensor::~PosSensor() {}

bool PosSensor::areAllSensorsReady() const
{
    for (size_t i = 0U; i < SENSOR_COUNT; ++i)
    {
        if (mSensors[i] == nullptr || !device_is_ready(mSensors[i]))
        {
            return false;
        }
    }
    return true;
}

std::optional<PosSensorMath::PositionEstimate> PosSensor::estimatePosition() const
{
    if (!mLUTReady)
    {
        LOG_ERR("LUT is not ready, cannot estimate position");
        return std::nullopt;
    }

    const auto currentVals = readRawValues();
    if (!currentVals.has_value())
    {
        LOG_ERR("Failed to read sensor values");
        return std::nullopt;
    }

    const auto estimate = PosSensorMath::estimatePosition(mSensorLUT.data(), mSensorLUT.size(), *currentVals);
    if (!estimate.has_value())
    {
        LOG_ERR("Failed to estimate position from LUT");
        return std::nullopt;
    }

    if (estimate->positionUnits < 0.0f || estimate->positionUnits > static_cast<float>(CONFIG_IB_PUMP_RESERVOIR_VOLUME))
    {
        LOG_ERR("Interpolated position out of bounds: %.3f", static_cast<double>(estimate->positionUnits));
        return std::nullopt;
    }

    if (estimate->magneticAnomaly)
    {
        LOG_WRN("Magnetic field anomaly detected (pos=%.3f U, residual=%.3f)",
                static_cast<double>(estimate->positionUnits), static_cast<double>(estimate->featureResidual));
    }
    else
    {
        LOG_DBG("Interpolated position: %f (residual=%.3f)", static_cast<double>(estimate->positionUnits),
                static_cast<double>(estimate->featureResidual));
    }
    return estimate;
}

std::optional<float> PosSensor::getPosition() const
{
    const auto estimate = estimatePosition();
    if (!estimate.has_value() || estimate->magneticAnomaly)
    {
        return std::nullopt;
    }
    return estimate->positionUnits;
}

bool PosSensor::storePositionToLUT(int position, const PosSensorReading &reading)
{
    if (position < 0 || position >= static_cast<int>(mSensorLUT.size()))
    {
        LOG_ERR("Position %d is out of bounds for LUT", position);
        return false;
    }

    if (reading.sensorCount != SENSOR_COUNT || !PosSensorMath::isValidReading(reading))
    {
        LOG_ERR("Invalid scaled sensor reading for LUT position %d (count=%u)", position, reading.sensorCount);
        return false;
    }

    // Invalidate calibration readiness before mutating any entry so an interrupted replacement sweep
    // can never leave a partially overwritten LUT marked calibrated.
    mLUTReady = false;
    mSensorLUT[static_cast<size_t>(position)] = reading;

    if (position == CONFIG_IB_PUMP_RESERVOIR_VOLUME)
    {
        return postProcessLUT();
    }

    return true;
}

bool PosSensor::postProcessLUT()
{
    if (mLUTReady)
    {
        LOG_DBG("LUT is already ready, skipping post-processing");
        return true;
    }

    if (!areAllSensorsReady())
    {
        LOG_ERR("Calibration self-test failed: not all %zu TMAG5273 sensors are ready", SENSOR_COUNT);
        return false;
    }

    const PosSensorMath::CalibrationSelfTestResult selfTest = PosSensorMath::validateCalibrationLUT(
        mSensorLUT.data(), mSensorLUT.size(), static_cast<uint8_t>(SENSOR_COUNT), CAL_JITTER_LIMIT_PCT);
    if (!selfTest.passed)
    {
        LOG_ERR("Calibration self-test failed (reason=%u, sensor=%u, pos=%u, p95Jitter=%.1f%%, minPeak=%.1f G, "
                "minSpan=%.1f G)",
                static_cast<unsigned>(selfTest.reason), static_cast<unsigned>(selfTest.failingSensorIndex),
                static_cast<unsigned>(selfTest.failingPositionIndex), static_cast<double>(selfTest.p95StepJitterPct),
                static_cast<double>(selfTest.minPeakGauss), static_cast<double>(selfTest.minSpanGauss));
        return false;
    }

    if (!PosSensorMath::smoothLUT(mSensorLUT.data(), mSensorLUT.size()))
    {
        LOG_ERR("Position sensor LUT incomplete or invalid");
        return false;
    }

    const PosSensorMath::CalibrationSelfTestResult smoothedTest = PosSensorMath::validateCalibrationLUT(
        mSensorLUT.data(), mSensorLUT.size(), static_cast<uint8_t>(SENSOR_COUNT), CAL_JITTER_LIMIT_PCT);
    if (!smoothedTest.passed)
    {
        LOG_ERR("Smoothed calibration LUT failed self-test (reason=%u, sensor=%u, pos=%u)",
                static_cast<unsigned>(smoothedTest.reason), static_cast<unsigned>(smoothedTest.failingSensorIndex),
                static_cast<unsigned>(smoothedTest.failingPositionIndex));
        return false;
    }

    if (!PosSensorMath::packLUT(mSensorLUT.data(), mSensorLUT.size(), static_cast<uint8_t>(SENSOR_COUNT),
                                sPackedLutBuf.data(), sPackedLutBuf.size()))
    {
        LOG_ERR("Failed to pack position LUT for NVS persistence");
        return false;
    }

    if (!mLutStore.commitPassed(sPackedLutBuf.data(), sPackedLutBuf.size()))
    {
        LOG_ERR("Failed to save position LUT");
        return false;
    }

    mLUTReady = true;
    LOG_INF(
        "Position sensor LUT self-test passed and saved (%zu sensors, %zu bytes, p95Jitter=%.1f%%, smoothed=%.1f%%)",
        SENSOR_COUNT, PACKED_LUT_BYTES, static_cast<double>(selfTest.p95StepJitterPct),
        static_cast<double>(smoothedTest.p95StepJitterPct));
    return true;
}

std::optional<PosSensorReading> PosSensor::readRawValues() const
{
    PosSensorReading reading = {};
    reading.sensorCount = static_cast<uint8_t>(SENSOR_COUNT);

    for (size_t i = 0; i < SENSOR_COUNT; ++i)
    {
        if (!device_is_ready(mSensors[i]))
        {
            LOG_ERR("Position sensor %zu is not ready", i);
            return std::nullopt;
        }

        if (sensor_sample_fetch(mSensors[i]) < 0)
        {
            LOG_ERR("Failed to fetch sample from position sensor %zu", i);
            return std::nullopt;
        }

        struct sensor_value magX = {};
        struct sensor_value magZ = {};
        const int errX = sensor_channel_get(mSensors[i], SENSOR_CHAN_MAGN_X, &magX);
        const int errZ = sensor_channel_get(mSensors[i], SENSOR_CHAN_MAGN_Z, &magZ);
        if (errX < 0 || errZ < 0)
        {
            LOG_ERR("Failed to read magnetic channels on sensor %zu: %d %d", i, errX, errZ);
            return std::nullopt;
        }

        reading.sensors[i].x = PosSensorMath::transformGaussToScaled(magX.val1, magX.val2);
        reading.sensors[i].z = PosSensorMath::transformGaussToScaled(magZ.val1, magZ.val2);
    }

    if (!PosSensorMath::isValidReading(reading))
    {
        LOG_ERR("Scaled sensor value out of bounds");
        return std::nullopt;
    }

    return reading;
}

bool PosSensor::applyPackedLUT(const uint8_t *packed, size_t len)
{
    if (packed == nullptr || len != PACKED_LUT_BYTES)
    {
        LOG_WRN("Ignoring position LUT with size %zu (expected %zu); recalibration required", len, PACKED_LUT_BYTES);
        return false;
    }

    if (!PosSensorMath::unpackLUT(packed, len, static_cast<uint8_t>(SENSOR_COUNT), mSensorLUT.data(),
                                  mSensorLUT.size()))
    {
        LOG_WRN("Ignoring invalid or sensor-count-mismatched position LUT; recalibration required");
        return false;
    }

    if (!areAllSensorsReady())
    {
        LOG_WRN("Not all %zu TMAG5273 sensors are ready; blocking calibration ready state", SENSOR_COUNT);
        return false;
    }

    const PosSensorMath::CalibrationSelfTestResult selfTest = PosSensorMath::validateCalibrationLUT(
        mSensorLUT.data(), mSensorLUT.size(), static_cast<uint8_t>(SENSOR_COUNT), CAL_JITTER_LIMIT_PCT);
    if (!selfTest.passed)
    {
        LOG_WRN("Loaded position LUT failed self-test (reason=%u); recalibration required",
                static_cast<unsigned>(selfTest.reason));
        return false;
    }

    LOG_INF("Position sensor LUT loaded successfully (%zu sensors, %zu bytes)", SENSOR_COUNT, PACKED_LUT_BYTES);
    return true;
}
