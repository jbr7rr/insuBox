#ifndef IPOS_SENSOR_H
#define IPOS_SENSOR_H

#include <pump/insubox/posSensor/PosSensorMath.h>

#include <optional>

/**
 * @brief Hardware abstraction interface for the Hall-effect plunger position sensor array.
 */
class IPosSensor
{
public:
    /**
     * @brief Virtual destructor.
     */
    virtual ~IPosSensor() = default;

    /**
     * @brief Report whether a valid calibration lookup table is loaded and ready.
     *
     * @return True if calibrated, false otherwise.
     */
    virtual bool isCalibrated() const = 0;

    /**
     * @brief Estimate the current plunger position in insulin Units from live sensor readings.
     *
     * @return Estimated plunger position in Units, or `std::nullopt` if uncalibrated or read fails.
     */
    virtual std::optional<float> getPosition() const = 0;

    /**
     * @brief Estimate plunger position together with stray magnetic field anomaly diagnostics.
     *
     * Defaults to delegating to `getPosition()` with zero residual and no magnetic anomaly.
     *
     * @return `PosSensorMath::PositionEstimate` on success, or `std::nullopt` if uncalibrated or read fails.
     */
    virtual std::optional<PosSensorMath::PositionEstimate> estimatePosition() const
    {
        const auto pos = getPosition();
        if (!pos.has_value())
        {
            return std::nullopt;
        }
        return PosSensorMath::PositionEstimate{*pos, 0.0f, false};
    }

    /**
     * @brief Read raw scaled (0.1 Gauss) magnetic axis values from all configured sensors.
     *
     * @return Scaled `PosSensorReading` on success, or `std::nullopt` on I2C/sensor read failure.
     */
    virtual std::optional<PosSensorReading> readRawValues() const = 0;

    /**
     * @brief Store a calibration sample into the lookup table at @p position.
     *
     * @param position Integer calibration index in Units (`0..RESERVOIR_VOLUME`).
     * @param reading Scaled 0.1 Gauss sensor reading captured at @p position.
     * @return True if stored (and post-processed when complete), false on invalid input or error.
     */
    virtual bool storePositionToLUT(int position, const PosSensorReading &reading) = 0;

    /**
     * @brief Invalidate any active RAM and persisted NVS calibration LUT (fail-closed before recalibration).
     *
     * @return True if RAM and persisted LUT were invalidated (or none existed), false if NVS deletion failed.
     */
    virtual bool invalidateCalibration()
    {
        return true;
    }
};

#endif // IPOS_SENSOR_H
