#ifndef IPOS_SENSOR_H
#define IPOS_SENSOR_H

#include <pump/insubox/posSensor/PosSensorMath.h>

#include <cstdint>
#include <optional>

/// Outcome of loading the saved calibration LUT again after a stopped calibration sweep.
enum class LutRestoreResult : uint8_t
{
    RESTORED = 0U,  ///< A trusted saved LUT is loaded again.
    NO_TRUSTED_LUT, ///< There is no saved LUT, or it is blocked by an unresolved sweep. The sensor is uncalibrated.
    STORAGE_ERROR   ///< Storage failed. The sensor is uncalibrated, and the saved LUT stays blocked at boot.
};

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
     * @brief Save a durable sweep marker before a calibration sweep moves the plunger.
     *
     * While the marker is saved, a boot does not load the saved LUT. Only a passing sweep or a deliberate stop
     * (`restoreSavedLUT()`) removes it. So a failed sweep cannot leave a rejected LUT that loads after a reboot,
     * even if storage fails later.
     *
     * @return True if the marker is saved. False on a storage error: the sweep must not start.
     */
    virtual bool beginCalibration() = 0;

    /**
     * @brief Load the saved calibration LUT again after a deliberately stopped calibration sweep.
     *
     * @return `LutRestoreResult::RESTORED` if a trusted LUT is loaded and passed the self-test. Otherwise the
     *         sensor stays uncalibrated.
     */
    virtual LutRestoreResult restoreSavedLUT() = 0;

    /**
     * @brief Mark the sensor uncalibrated and reject the saved LUT, so neither a stop nor a reboot loads it again.
     *
     * @return True if the saved LUT is deleted (or was not there), false on a storage error.
     */
    virtual bool clearLUT() = 0;
};

#endif // IPOS_SENSOR_H
