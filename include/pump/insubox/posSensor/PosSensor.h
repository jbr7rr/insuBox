#ifndef POS_SENSOR_H
#define POS_SENSOR_H

#include <pump/insubox/posSensor/IPosSensor.h>
#include <pump/insubox/posSensor/PosLutStore.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/settings/settings.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#define IB_POS_SENSOR_NODE DT_ALIAS(pos_sensor)
#define IB_POS_SENSOR_DEV(node_id, prop, idx) DEVICE_DT_GET(DT_PHANDLE_BY_IDX(node_id, prop, idx))

#if DT_PROP_LEN(IB_POS_SENSOR_NODE, sensors) == 2
#pragma message(                                                                                                       \
    "WARNING: 2-sensor TMAG5273 configuration is deprecated and scheduled for removal; migrate to 3 sensors (insubox_v0_3)")
#endif

class PosSensor : public IPosSensor
{
public:
    static constexpr size_t SENSOR_COUNT = DT_PROP_LEN(IB_POS_SENSOR_NODE, sensors);
    static constexpr size_t LUT_ENTRIES = CONFIG_IB_PUMP_RESERVOIR_VOLUME + 1;
    static constexpr size_t PACKED_LUT_BYTES = PosSensorMath::packedLutByteSize(LUT_ENTRIES, SENSOR_COUNT);

    static_assert(SENSOR_COUNT >= 2 && SENSOR_COUNT <= PosSensorReading::MAX_SENSORS,
                  "PosSensor supports 2 or 3 collinear TMAG5273 sensors");
    static_assert(PACKED_LUT_BYTES <= 4000U,
                  "Packed position LUT must fit inside a single 4096-byte NVS sector with metadata overhead");

    /**
     * @brief Construct PosSensor, verify Devicetree sensor devices, and load any persisted calibration LUT.
     */
    PosSensor();

    /**
     * @brief Destroy the PosSensor instance.
     */
    ~PosSensor() override;

    /**
     * @brief Report whether a valid calibration lookup table is loaded and ready.
     *
     * @return True if calibrated, false otherwise.
     */
    bool isCalibrated() const override
    {
        return mLUTReady;
    }

    /**
     * @brief Report whether all Devicetree-configured collinear TMAG5273 sensors are ready.
     *
     * @return True if every configured sensor reports `device_is_ready() == true`, false otherwise.
     */
    bool areAllSensorsReady() const;

    /**
     * @brief Read all sensors and interpolate the current plunger position in Units from the LUT.
     *
     * @return Estimated plunger position in Units, or `std::nullopt` if uncalibrated or read fails.
     */
    std::optional<float> getPosition() const override;

    /**
     * @brief Read all sensors, interpolate plunger position, and evaluate stray magnetic field checks.
     *
     * @return `PosSensorMath::PositionEstimate` on success, or `std::nullopt` if uncalibrated or read fails.
     */
    std::optional<PosSensorMath::PositionEstimate> estimatePosition() const override;

    /**
     * @brief Read all configured collinear magnetic sensors (counted via Devicetree) and return scaled 0.1 Gauss data.
     *
     * @return Scaled `PosSensorReading` on success, or `std::nullopt` if any sensor fails.
     */
    std::optional<PosSensorReading> readRawValues() const override;

    /**
     * @brief Store a validated sensor reading in the lookup table (LUT).
     *
     * @param position Integer position index to store in the LUT.
     * @param reading Scaled 0.1 Gauss reading to store.
     * @return True if the position was successfully stored in the LUT, false otherwise.
     */
    bool storePositionToLUT(int position, const PosSensorReading &reading) override;

    /**
     * @brief Save the durable sweep marker (`PosLutStore::beginSweep()`) before a calibration sweep.
     *
     * @return True if the marker is saved, false on a settings error.
     */
    bool beginCalibration() override;

    /**
     * @brief Remove the sweep marker after a stopped sweep, then load the saved LUT again and run its self-test.
     *
     * @return `LutRestoreResult::RESTORED` if a trusted saved LUT is active again. Otherwise uncalibrated.
     */
    LutRestoreResult restoreSavedLUT() override;

    /**
     * @brief Mark the sensor uncalibrated and reject the saved LUT (`PosLutStore::rejectSaved()`).
     *
     * @return True if the saved LUT is deleted (or was never saved), false on a settings error.
     */
    bool clearLUT() override;

private:
    std::array<const struct device *, SENSOR_COUNT> mSensors = {
        DT_FOREACH_PROP_ELEM_SEP(IB_POS_SENSOR_NODE, sensors, IB_POS_SENSOR_DEV, (, )),
    };

    std::array<PosSensorReading, LUT_ENTRIES> mSensorLUT = {};
    bool mLUTReady = false;
    PosLutStore mLutStore;

    bool postProcessLUT();
    bool loadSavedLUT();
    bool applyPackedLUT(const uint8_t *packed, size_t len);
};

#endif // POS_SENSOR_H
