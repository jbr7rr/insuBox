#include <pump/insubox/posSensor/PosSensor.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <array>
#include <cstring>

LOG_MODULE_REGISTER(PosSensor, LOG_LEVEL_DBG);

namespace
{
    constexpr char SETTINGS_SUB_KEY[] = "ibs";
    constexpr char SETTINGS_POS_LUT_KEY[] = "posLUT";
    constexpr char SETTINGS_POS_LUT_FULL_KEY[] = "ibs/posLUT";

#ifdef CONFIG_IB_DEBUG_RELAX_CALIBRATION_JITTER
    constexpr float CAL_JITTER_LIMIT_PCT = PosSensorMath::BENCH_CALIBRATION_P95_JITTER_PCT;
#else
    constexpr float CAL_JITTER_LIMIT_PCT = PosSensorMath::MAX_CALIBRATION_P95_JITTER_PCT;
#endif
} // namespace

PosSensor::PosSensor()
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
    const int err = settings_load_subtree_direct(
        SETTINGS_SUB_KEY,
        [](const char *key, size_t len, settings_read_cb read_cb, void *cb_arg, void *param) {
            return static_cast<PosSensor *>(param)->loadCb(key, len, read_cb, cb_arg, param);
        },
        this);
    if (err < 0)
    {
        LOG_ERR("Failed to load saved position LUT: %d", err);
        mLUTReady = false;
    }
    return mLUTReady;
}

bool PosSensor::restoreSavedLUT()
{
    const bool restored = loadSavedLUT();
    if (!restored)
    {
        LOG_WRN("No valid saved position LUT to restore; recalibration required");
    }
    return restored;
}

bool PosSensor::clearLUT()
{
    mLUTReady = false;
    const int err = settings_delete(SETTINGS_POS_LUT_FULL_KEY);
    if (err < 0 && err != -ENOENT)
    {
        LOG_ERR("Failed to delete saved position LUT: %d", err);
        // Fallback for the next boot: loadCb() ignores a record of the wrong size, so a 1-byte record
        // keeps the rejected table from loading again. The deletion still counts as a storage fault.
        const uint8_t invalidRecord = 0U;
        const int saveErr = settings_save_one(SETTINGS_POS_LUT_FULL_KEY, &invalidRecord, sizeof(invalidRecord));
        if (saveErr < 0)
        {
            LOG_ERR("Failed to overwrite saved position LUT: %d", saveErr);
        }
        else
        {
            LOG_WRN("Saved position LUT overwritten with an invalid record");
        }
        return false;
    }
    LOG_WRN("Position sensor calibration cleared; recalibration required");
    return true;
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

    static std::array<uint8_t, PACKED_LUT_BYTES> packedBuf = {};
    if (!PosSensorMath::packLUT(mSensorLUT.data(), mSensorLUT.size(), static_cast<uint8_t>(SENSOR_COUNT),
                                packedBuf.data(), packedBuf.size()))
    {
        LOG_ERR("Failed to pack position LUT for NVS persistence");
        return false;
    }

    const int saveErr = settings_save_one(SETTINGS_POS_LUT_FULL_KEY, packedBuf.data(), packedBuf.size());
    if (saveErr < 0)
    {
        LOG_ERR("Failed to save position LUT to settings: %d", saveErr);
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

int PosSensor::loadCb(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg, void *param)
{
    (void)param;

    if (key == nullptr || read_cb == nullptr)
    {
        LOG_ERR("Invalid settings load callback arguments");
        return -EINVAL;
    }

    if (strcmp(key, SETTINGS_POS_LUT_KEY) == 0)
    {
        if (len != PACKED_LUT_BYTES)
        {
            LOG_WRN("Ignoring position LUT with size mismatch: %zu bytes (expected %zu); recalibration required", len,
                    PACKED_LUT_BYTES);
            return 0;
        }

        static std::array<uint8_t, PACKED_LUT_BYTES> packedBuf = {};
        LOG_DBG("Loading position LUT from settings");
        const ssize_t readLen = read_cb(cb_arg, packedBuf.data(), packedBuf.size());
        if (readLen <= 0 || readLen != static_cast<ssize_t>(packedBuf.size()))
        {
            LOG_ERR("Failed to read position LUT from settings: %d", static_cast<int>(readLen));
            return -EIO;
        }

        if (!PosSensorMath::unpackLUT(packedBuf.data(), packedBuf.size(), static_cast<uint8_t>(SENSOR_COUNT),
                                      mSensorLUT.data(), mSensorLUT.size()))
        {
            LOG_WRN("Ignoring invalid or sensor-count-mismatched position LUT; recalibration required");
            return 0;
        }

        if (!areAllSensorsReady())
        {
            LOG_WRN("Not all %zu TMAG5273 sensors are ready; blocking calibration ready state", SENSOR_COUNT);
            return 0;
        }

        const PosSensorMath::CalibrationSelfTestResult selfTest = PosSensorMath::validateCalibrationLUT(
            mSensorLUT.data(), mSensorLUT.size(), static_cast<uint8_t>(SENSOR_COUNT), CAL_JITTER_LIMIT_PCT);
        if (!selfTest.passed)
        {
            LOG_WRN("Loaded position LUT failed self-test (reason=%u); recalibration required",
                    static_cast<unsigned>(selfTest.reason));
            return 0;
        }

        mLUTReady = true;
        LOG_INF("Position sensor LUT loaded successfully (%zu sensors, %zu bytes)", SENSOR_COUNT, PACKED_LUT_BYTES);
        return 0;
    }

    return 0;
}
