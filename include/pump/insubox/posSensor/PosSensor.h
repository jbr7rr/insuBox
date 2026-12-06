#ifndef POS_SENSOR_H
#define POS_SENSOR_H

#include <pump/insubox/posSensor/PosSensorMath.h>
#include <zephyr/device.h>
#include <zephyr/settings/settings.h>

#include <array>
#include <optional>

class PosSensor
{
public:
    PosSensor();
    ~PosSensor();

    bool isCalibrated() const
    {
        return mLUTReady;
    }

    std::optional<float> getPosition() const;

    /**
     * @brief Reads the top and bottom sensors and returns the scaled 0.1 Gauss reading.
     * @return Scaled reading on success, std::nullopt if either sensor fails.
     */
    std::optional<PosSensorReading> readRawValues() const;

    /**
     * @brief Reads the top and bottom sensors and stores the position in the lookup table (LUT).
     * @param position The position to store in the lookup table (LUT).
     *
     * Only whole numbers are allowed for input, as the LUT is indexed by integers.
     *
     * @return True if the position was successfully stored in the LUT, false otherwise.
     */
    bool storePositionToLUT(int position);

private:
    const struct device *mTopSensor = DEVICE_DT_GET(DT_ALIAS(mag_top));
    const struct device *mBottomSensor = DEVICE_DT_GET(DT_ALIAS(mag_bottom));

    std::array<PosSensorReading, CONFIG_IB_PUMP_RESERVOIR_VOLUME + 1> mSensorLUT = {};
    bool mLUTReady = false;

    bool postProcessLUT();
    int loadCb(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg, void *param);
};

#endif // POS_SENSOR_H
