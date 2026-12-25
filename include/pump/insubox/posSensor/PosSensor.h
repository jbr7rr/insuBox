#ifndef POS_SENSOR_H
#define POS_SENSOR_H

#include <pump/insubox/posSensor/IPosSensor.h>
#include <zephyr/device.h>
#include <zephyr/settings/settings.h>

#include <array>
#include <cstddef>
#include <optional>

class PosSensor : public IPosSensor
{
public:
#if DT_NODE_EXISTS(DT_ALIAS(mag_mid))
    static constexpr size_t SENSOR_COUNT = 3;
#else
    static constexpr size_t SENSOR_COUNT = 2;
#endif
    static_assert(SENSOR_COUNT >= 2 && SENSOR_COUNT <= PosSensorReading::MAX_SENSORS,
                  "PosSensor supports 2 or 3 collinear TMAG5273 sensors");

    PosSensor();
    ~PosSensor() override;

    bool isCalibrated() const override
    {
        return mLUTReady;
    }

    std::optional<float> getPosition() const override;

    /**
     * @brief Reads all configured collinear magnetic sensors (2 on rev_zero, 3 on v0.3)
     *        and returns the scaled 0.1 Gauss reading.
     * @return Scaled reading on success, std::nullopt if any sensor fails.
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
#if DT_NODE_EXISTS(DT_ALIAS(mag_mid))
    std::array<const struct device *, SENSOR_COUNT> mSensors = {
        DEVICE_DT_GET(DT_ALIAS(mag_top)),
        DEVICE_DT_GET(DT_ALIAS(mag_mid)),
        DEVICE_DT_GET(DT_ALIAS(mag_bottom)),
    };
#else
    std::array<const struct device *, SENSOR_COUNT> mSensors = {
        DEVICE_DT_GET(DT_ALIAS(mag_top)),
        DEVICE_DT_GET(DT_ALIAS(mag_bottom)),
    };
#endif

    std::array<PosSensorReading, CONFIG_IB_PUMP_RESERVOIR_VOLUME + 1> mSensorLUT = {};
    bool mLUTReady = false;

    bool postProcessLUT();
    int loadCb(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg, void *param);
};

#endif // POS_SENSOR_H
