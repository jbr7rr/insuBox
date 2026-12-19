#include <pump/insubox/posSensor/PosSensor.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include <cstring>

LOG_MODULE_REGISTER(PosSensor, LOG_LEVEL_DBG);

namespace
{
    constexpr char SETTINGS_SUB_KEY[] = "ibs";
    constexpr char SETTINGS_POS_LUT_KEY[] = "posLUT";
    constexpr char SETTINGS_POS_LUT_FULL_KEY[] = "ibs/posLUT";
}

PosSensor::PosSensor()
{
    if (!device_is_ready(mTopSensor))
    {
        LOG_ERR("Top sensor is not ready");
    }

    if (!device_is_ready(mBottomSensor))
    {
        LOG_ERR("Bottom sensor is not ready");
    }

    settings_subsys_init();
    settings_load_subtree_direct(
        SETTINGS_SUB_KEY,
        [](const char *key, size_t len, settings_read_cb read_cb, void *cb_arg, void *param) {
            return static_cast<PosSensor *>(param)->loadCb(key, len, read_cb, cb_arg, param);
        },
        this);
}

PosSensor::~PosSensor() {}

std::optional<float> PosSensor::getPosition() const
{
    if (!mLUTReady)
    {
        LOG_ERR("LUT is not ready, cannot get position");
        return std::nullopt;
    }

    const auto currentVals = readRawValues();
    if (!currentVals.has_value())
    {
        LOG_ERR("Failed to read sensor values");
        return std::nullopt;
    }

    LOG_DBG("Current sensor values - Top: X=%u, Z=%u; Bottom: X=%u, Z=%u", currentVals->x1, currentVals->z1,
            currentVals->x2, currentVals->z2);

    const auto position = PosSensorMath::interpolateLUTPosition(mSensorLUT.data(), mSensorLUT.size(), *currentVals);
    if (!position.has_value())
    {
        LOG_ERR("Failed to interpolate position from LUT");
        return std::nullopt;
    }

    if (*position < 0.0f || *position > static_cast<float>(CONFIG_IB_PUMP_RESERVOIR_VOLUME))
    {
        LOG_ERR("Interpolated position out of bounds: %.3f", static_cast<double>(*position));
        return std::nullopt;
    }

    LOG_DBG("Interpolated position: %f", static_cast<double>(*position));
    return position;
}

bool PosSensor::storePositionToLUT(int position, const PosSensorReading &reading)
{
    if (position < 0 || position >= static_cast<int>(mSensorLUT.size()))
    {
        LOG_ERR("Position %d is out of bounds for LUT", position);
        return false;
    }

    if (reading.x1 > PosSensorMath::SCALED_MAX || reading.z1 > PosSensorMath::SCALED_MAX ||
        reading.x2 > PosSensorMath::SCALED_MAX || reading.z2 > PosSensorMath::SCALED_MAX)
    {
        LOG_ERR("Scaled sensor reading out of bounds for LUT position %d", position);
        return false;
    }

    mSensorLUT[static_cast<size_t>(position)] = reading;

    LOG_DBG("Stored position %d: x1=%u, z1=%u; x2=%u, z2=%u", position, reading.x1, reading.z1, reading.x2, reading.z2);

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

    if (!PosSensorMath::smoothLUT(mSensorLUT.data(), mSensorLUT.size()))
    {
        LOG_ERR("Position sensor LUT incomplete or invalid");
        return false;
    }

    int saveErr =
        settings_save_one(SETTINGS_POS_LUT_FULL_KEY, mSensorLUT.data(), mSensorLUT.size() * sizeof(PosSensorReading));
    if (saveErr < 0)
    {
        LOG_ERR("Failed to save position LUT to settings: %d", saveErr);
    }

    // Mark as ready even if persistent storage fails, so the LUT remains usable until power-off
    mLUTReady = true;
    LOG_INF("Position sensor LUT post-processed successfully");
    return true;
}

std::optional<PosSensorReading> PosSensor::readRawValues() const
{
    if (!device_is_ready(mTopSensor) || !device_is_ready(mBottomSensor))
    {
        LOG_ERR("Position sensors are not ready");
        return std::nullopt;
    }

    if (sensor_sample_fetch(mTopSensor) < 0 || sensor_sample_fetch(mBottomSensor) < 0)
    {
        LOG_ERR("Failed to fetch samples from position sensors");
        return std::nullopt;
    }

    struct sensor_value topMagX = {};
    struct sensor_value topMagZ = {};
    struct sensor_value bottomMagX = {};
    struct sensor_value bottomMagZ = {};

    const int errTopX = sensor_channel_get(mTopSensor, SENSOR_CHAN_MAGN_X, &topMagX);
    const int errTopZ = sensor_channel_get(mTopSensor, SENSOR_CHAN_MAGN_Z, &topMagZ);
    const int errBotX = sensor_channel_get(mBottomSensor, SENSOR_CHAN_MAGN_X, &bottomMagX);
    const int errBotZ = sensor_channel_get(mBottomSensor, SENSOR_CHAN_MAGN_Z, &bottomMagZ);
    if (errTopX < 0 || errTopZ < 0 || errBotX < 0 || errBotZ < 0)
    {
        LOG_ERR("Failed to read magnetic channels: %d %d %d %d", errTopX, errTopZ, errBotX, errBotZ);
        return std::nullopt;
    }

    struct sensor_value topTemp = {};
    struct sensor_value botTemp = {};
    if (sensor_channel_get(mTopSensor, SENSOR_CHAN_DIE_TEMP, &topTemp) == 0 &&
        sensor_channel_get(mBottomSensor, SENSOR_CHAN_DIE_TEMP, &botTemp) == 0)
    {
        LOG_DBG("Position sensor die temp - Top: %.2f C; Bottom: %.2f C", sensor_value_to_double(&topTemp),
                sensor_value_to_double(&botTemp));
    }

    const PosSensorReading reading = {
        PosSensorMath::transformGaussToScaled(topMagX.val1, topMagX.val2),
        PosSensorMath::transformGaussToScaled(topMagZ.val1, topMagZ.val2),
        PosSensorMath::transformGaussToScaled(bottomMagX.val1, bottomMagX.val2),
        PosSensorMath::transformGaussToScaled(bottomMagZ.val1, bottomMagZ.val2),
    };

    if (reading.x1 > PosSensorMath::SCALED_MAX || reading.z1 > PosSensorMath::SCALED_MAX ||
        reading.x2 > PosSensorMath::SCALED_MAX || reading.z2 > PosSensorMath::SCALED_MAX)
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
        const size_t expectedBytes = mSensorLUT.size() * sizeof(PosSensorReading);
        if (len != expectedBytes)
        {
            LOG_WRN("Ignoring position LUT with size mismatch: %zu bytes (expected %zu); recalibration required", len,
                    expectedBytes);
            return 0;
        }
        LOG_DBG("Loading position LUT from settings");
        const ssize_t readLen = read_cb(cb_arg, mSensorLUT.data(), expectedBytes);
        if (readLen <= 0 || readLen != static_cast<ssize_t>(expectedBytes))
        {
            LOG_ERR("Failed to read position LUT from settings: %d", static_cast<int>(readLen));
            return -EIO;
        }
        mLUTReady = true;
        LOG_INF("Position sensor LUT loaded successfully");
        return 0;
    }

    return -ENOENT;
}
