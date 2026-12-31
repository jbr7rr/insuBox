#include <pump/insubox/posSensor/PosSensor.h>
#include <utils/ZmsStorage.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <array>
#include <cerrno>
#include <cstring>

LOG_MODULE_REGISTER(PosSensor, LOG_LEVEL_DBG);

namespace
{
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

    loadPersistedLUT();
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

bool PosSensor::invalidateCalibration()
{
    mLUTReady = false;
    mSensorLUT = {};
    const int delErr = ZmsStorage::getDefault().remove(StorageKey::POS_SENSOR_LUT);
    if (delErr < 0 && delErr != -ENOENT)
    {
        LOG_ERR("Failed to delete persisted position LUT from storage: %d", delErr);
        return false;
    }

    LOG_INF("Position sensor calibration LUT invalidated in RAM and storage");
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

    const int saveErr = ZmsStorage::getDefault().write(StorageKey::POS_SENSOR_LUT, packedBuf.data(), packedBuf.size());
    if (saveErr < 0)
    {
        LOG_ERR("Failed to save position LUT to storage: %d", saveErr);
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

void PosSensor::loadPersistedLUT()
{
    static std::array<uint8_t, PACKED_LUT_BYTES> packedBuf = {};
    size_t actualLen = 0U;
    const int rc =
        ZmsStorage::getDefault().read(StorageKey::POS_SENSOR_LUT, packedBuf.data(), packedBuf.size(), actualLen);
    if (rc == -ENOENT)
    {
        return;
    }
    if (rc != 0 || actualLen != PACKED_LUT_BYTES)
    {
        LOG_WRN("Ignoring invalid or damaged position LUT (rc=%d, len=%zu); recalibration required", rc, actualLen);
        return;
    }

    if (!PosSensorMath::unpackLUT(packedBuf.data(), packedBuf.size(), static_cast<uint8_t>(SENSOR_COUNT),
                                  mSensorLUT.data(), mSensorLUT.size()))
    {
        LOG_WRN("Ignoring invalid or sensor-count-mismatched position LUT; recalibration required");
        return;
    }

    if (!areAllSensorsReady())
    {
        LOG_WRN("Not all %zu TMAG5273 sensors are ready; blocking calibration ready state", SENSOR_COUNT);
        return;
    }

    const PosSensorMath::CalibrationSelfTestResult selfTest = PosSensorMath::validateCalibrationLUT(
        mSensorLUT.data(), mSensorLUT.size(), static_cast<uint8_t>(SENSOR_COUNT), CAL_JITTER_LIMIT_PCT);
    if (!selfTest.passed)
    {
        LOG_WRN("Loaded position LUT failed self-test (reason=%u); recalibration required",
                static_cast<unsigned>(selfTest.reason));
        return;
    }

    mLUTReady = true;
    LOG_INF("Position sensor LUT loaded successfully (%zu sensors, %zu bytes)", SENSOR_COUNT, PACKED_LUT_BYTES);
}
