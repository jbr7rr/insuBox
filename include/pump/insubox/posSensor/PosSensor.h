#ifndef POS_SENSOR_H
#define POS_SENSOR_H

#include <pump/insubox/posSensor/IPosSensor.h>
#include <zephyr/device.h>
#include <zephyr/settings/settings.h>

#include <array>
#include <optional>

class PosSensor : public IPosSensor
{
public:
    PosSensor();
    ~PosSensor() override;

    bool isCalibrated() const override
    {
        return mLUTReady;
    }

    std::optional<float> getPosition() const override;

    /**
     * @brief Reads the top and bottom sensors and returns the scaled 0.1 Gauss reading.
     * @return Scaled reading on success, std::nullopt if either sensor fails.
     */
    std::optional<PosSensorReading> readRawValues() const override;

    /**
     * @brief Stores a validated sensor reading in the lookup table (LUT).
     * @param position The integer position index to store in the LUT.
     * @param reading The scaled 0.1 Gauss reading to store.
     *
     * @return True if the position was successfully stored in the LUT, false otherwise.
     */
    bool storePositionToLUT(int position, const PosSensorReading &reading) override;

private:
    const struct device *mTopSensor = DEVICE_DT_GET(DT_ALIAS(mag_top));
    const struct device *mBottomSensor = DEVICE_DT_GET(DT_ALIAS(mag_bottom));

    std::array<PosSensorReading, CONFIG_IB_PUMP_RESERVOIR_VOLUME + 1> mSensorLUT = {};
    bool mLUTReady = false;

    bool postProcessLUT();
    int loadCb(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg, void *param);
};

#endif // POS_SENSOR_H
