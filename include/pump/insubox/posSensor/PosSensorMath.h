#ifndef POS_SENSOR_MATH_H
#define POS_SENSOR_MATH_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

// Y is disregarded, as it has a very low signal
struct MagAxisPair
{
    uint16_t x = 0;
    uint16_t z = 0;
};

struct PosSensorReading
{
    static constexpr size_t MAX_SENSORS = 3;

    std::array<MagAxisPair, MAX_SENSORS> sensors = {};
    uint8_t sensorCount = 2;

    /**
     * @brief Construct a 2-sensor `PosSensorReading` from scaled X/Z values.
     *
     * @param x1 Sensor 1 scaled X value (0.1 Gauss).
     * @param z1 Sensor 1 scaled Z value (0.1 Gauss).
     * @param x2 Sensor 2 scaled X value (0.1 Gauss).
     * @param z2 Sensor 2 scaled Z value (0.1 Gauss).
     * @return Populated 2-sensor `PosSensorReading`.
     */
    static constexpr PosSensorReading fromTwoSensors(uint16_t x1, uint16_t z1, uint16_t x2, uint16_t z2)
    {
        return {{{{x1, z1}, {x2, z2}, {0, 0}}}, 2};
    }

    /**
     * @brief Construct a 3-sensor `PosSensorReading` from scaled X/Z values.
     *
     * @param x1 Sensor 1 scaled X value (0.1 Gauss).
     * @param z1 Sensor 1 scaled Z value (0.1 Gauss).
     * @param x2 Sensor 2 scaled X value (0.1 Gauss).
     * @param z2 Sensor 2 scaled Z value (0.1 Gauss).
     * @param x3 Sensor 3 scaled X value (0.1 Gauss).
     * @param z3 Sensor 3 scaled Z value (0.1 Gauss).
     * @return Populated 3-sensor `PosSensorReading`.
     */
    static constexpr PosSensorReading fromThreeSensors(uint16_t x1, uint16_t z1, uint16_t x2, uint16_t z2, uint16_t x3,
                                                       uint16_t z3)
    {
        return {{{{x1, z1}, {x2, z2}, {x3, z3}}}, 3};
    }
};

namespace PosSensorMath
{
    constexpr float GAUSS_OFFSET = 2000.0f;
    constexpr float GAUSS_SCALE = 10.0f;
    // Soft-normalization radius R0 in Gauss for f(b) = b / (||b|| + R0).
    // 100 G was tuned on PETG filled-reservoir replays to suppress 1/r^3 radial standoff errors
    // into the 250..275 U tail (|B| < 330 G) without amplifying mid-stroke handoff noise (~150 U).
    constexpr float SOFT_NORM_RADIUS_GAUSS = 100.0f;
    constexpr uint16_t SCALED_MAX = 40000;
    constexpr int32_t MICRO_GAUSS_PER_GAUSS = 1000000;
    constexpr float MIN_CALIBRATION_PEAK_GAUSS = 50.0f;
    constexpr float MIN_CALIBRATION_SPAN_GAUSS = 30.0f;
    constexpr float MAX_CALIBRATION_AXIS_GAUSS =
        1320.0f; // TMAG5273 x2 low range (+/-1330 G) minus conversion tolerance
    constexpr float MAX_NORMAL_AXIS_GAUSS = MAX_CALIBRATION_AXIS_GAUSS;
    constexpr float MAX_NORMAL_MAGNITUDE_GAUSS = 900.0f;
    constexpr float MAX_NORMAL_FEATURE_RESIDUAL = 0.25f;
    constexpr float MAX_CALIBRATION_P95_JITTER_PCT = 20.0f;
    // Bench-only limit for v0.2 hardware (CONFIG_IB_DEBUG_RELAX_CALIBRATION_JITTER)
    constexpr float BENCH_CALIBRATION_P95_JITTER_PCT = 40.0f;
    constexpr float MAX_CALIBRATION_SELF_INTERP_ERR_U = 1.0f;

    /**
     * @brief Plunger position estimate and magnetic field sanity diagnostics from `estimatePosition()`.
     */
    struct PositionEstimate
    {
        float positionUnits = 0.0f;
        float featureResidual = 0.0f;
        bool magneticAnomaly = false;
    };

    /**
     * @brief Reason why an automated calibration LUT self-test failed.
     */
    enum class CalibrationFailReason : uint8_t
    {
        NONE = 0U,
        INVALID_INPUT,
        SENSOR_COUNT_MISMATCH,
        WEAK_MAGNET_SIGNAL,
        INSUFFICIENT_SENSOR_SPAN,
        SATURATED_SENSOR,
        NON_MONOTONIC_SENSOR_ORDER,
        NON_MONOTONIC_STROKE,
        EXCESSIVE_STEP_JITTER
    };

    /**
     * @brief Diagnostic result from `validateCalibrationLUT()`.
     */
    struct CalibrationSelfTestResult
    {
        bool passed = false;
        CalibrationFailReason reason = CalibrationFailReason::INVALID_INPUT;
        float p95StepJitterPct = 0.0f;
        float minPeakGauss = 0.0f;
        float minSpanGauss = 0.0f;
        uint8_t failingSensorIndex = 0U;
        uint16_t failingPositionIndex = 0U;
    };

    /**
     * @brief Compute the byte size of the compact NVS LUT representation.
     *
     * Format: 1-byte sensorCount header, `lutEntries * sensorCount` packed `MagAxisPair` records, and a CRC-32 of both.
     *
     * @param lutEntries Number of LUT entries (`RESERVOIR_VOLUME + 1`).
     * @param sensorCount Number of collinear Hall sensors.
     * @return Total packed byte size.
     */
    constexpr size_t packedLutByteSize(size_t lutEntries, size_t sensorCount)
    {
        return 1U + (lutEntries * sensorCount * sizeof(MagAxisPair)) + sizeof(uint32_t);
    }

    /**
     * @brief Validate sensorCount (`1..MAX_SENSORS`) and check all active X/Z channels are `<= SCALED_MAX`.
     *
     * @param reading Candidate sensor reading to validate.
     * @return True if valid, false otherwise.
     */
    bool isValidReading(const PosSensorReading &reading);

    /**
     * @brief Check whether any sensor axis is saturated or total field magnitude exceeds the normal envelope.
     *
     * @param sample Candidate scaled sensor reading.
     * @return True if the reading is invalid, axis-saturated, or exceeds `MAX_NORMAL_MAGNITUDE_GAUSS`.
     */
    bool hasMagneticMagnitudeAnomaly(const PosSensorReading &sample);

    /**
     * @brief Convert a Zephyr `sensor_value` into a `0..40000` scaled value with 0.1 Gauss resolution.
     *
     * @param val1 Integer Gauss component (`sensor_value.val1`).
     * @param val2 Fractional micro-Gauss component (`sensor_value.val2`).
     * @return Clamped scaled magnetic value in `0..SCALED_MAX`.
     */
    uint16_t transformGaussToScaled(int32_t val1, int32_t val2);

    /**
     * @brief Compute the squared 2*N-dimensional Euclidean distance between two scaled readings.
     *
     * @param a First scaled sensor reading.
     * @param b Second scaled sensor reading.
     * @return Squared distance on success, or `std::nullopt` if sensor counts are invalid or mismatched.
     */
    std::optional<float> sensorDistanceSquared(const PosSensorReading &a, const PosSensorReading &b);

    /**
     * @brief Compute the 2*N-dimensional Euclidean distance between two scaled readings.
     *
     * @param a First scaled sensor reading.
     * @param b Second scaled sensor reading.
     * @return Euclidean distance on success, or `std::nullopt` if sensor counts are invalid or mismatched.
     */
    std::optional<float> sensorDistance(const PosSensorReading &a, const PosSensorReading &b);

    /**
     * @brief Smooth interior LUT entries with a symmetric `[0.3, 0.4, 0.3]` kernel while keeping endpoints unshifted.
     *
     * @param lut Pointer to LUT array to smooth in place.
     * @param size Number of entries in @p lut.
     * @return True on success, or false if invalid, mismatched sensor counts, or any entry is all-zero.
     */
    bool smoothLUT(PosSensorReading *lut, size_t size);

    /**
     * @brief Pack a validated LUT into a compact NVS buffer (1-byte sensorCount + active `MagAxisPair`s).
     *
     * @param lut Pointer to source LUT entries.
     * @param lutEntries Number of entries in @p lut.
     * @param sensorCount Number of active sensors per entry.
     * @param outBuf Destination byte buffer.
     * @param outBufSize Capacity of @p outBuf in bytes.
     * @return True if packed successfully, false on invalid inputs or insufficient buffer capacity.
     */
    bool packLUT(const PosSensorReading *lut, size_t lutEntries, uint8_t sensorCount, uint8_t *outBuf,
                 size_t outBufSize);

    /**
     * @brief Unpack and validate every entry of a compact NVS LUT buffer into `lut[0..lutEntries-1]`.
     *
     * @param inBuf Source byte buffer loaded from NVS.
     * @param inBufSize Number of bytes in @p inBuf.
     * @param expectedSensorCount Expected number of sensors configured in Devicetree.
     * @param lut Destination LUT array.
     * @param lutEntries Expected number of entries in @p lut.
     * @return True if unpacked and validated successfully, false otherwise.
     */
    bool unpackLUT(const uint8_t *inBuf, size_t inBufSize, uint8_t expectedSensorCount, PosSensorReading *lut,
                   size_t lutEntries);

    /**
     * @brief Estimate plunger position and detect stray magnetic fields from an N-sensor LUT.
     *
     * Projects onto adjacent LUT segments in soft-normalized per-sensor 2D vector space `f(b) = b / (||b|| + R0)` for
     * radial/thermal robustness, and flags `magneticAnomaly` on axis saturation (`>= MAX_NORMAL_AXIS_GAUSS`), plunger
     * magnitude envelope exceedance (`> MAX_NORMAL_MAGNITUDE_GAUSS`), or off-LUT feature residual
     * (`> MAX_NORMAL_FEATURE_RESIDUAL`).
     *
     * @param lut Pointer to calibrated LUT array.
     * @param size Number of entries in @p lut.
     * @param sample Live scaled sensor reading.
     * @return `PositionEstimate` on success, or `std::nullopt` on invalid inputs.
     */
    std::optional<PositionEstimate> estimatePosition(const PosSensorReading *lut, size_t size,
                                                     const PosSensorReading &sample);

    /**
     * @brief Estimate plunger position from an N-sensor LUT using nearest-point lookup and clamped segment projection.
     *
     * Projects onto adjacent LUT segments in soft-normalized per-sensor 2D vector space `f(b) = b / (||b|| + R0)` for
     * radial/thermal robustness.
     *
     * @param lut Pointer to calibrated LUT array.
     * @param size Number of entries in @p lut.
     * @param sample Live scaled sensor reading.
     * @return Estimated plunger position in Units, or `std::nullopt` on invalid inputs.
     */
    std::optional<float> interpolateLUTPosition(const PosSensorReading *lut, size_t size,
                                                const PosSensorReading &sample);

    /**
     * @brief Run mandatory automated calibration self-test checks on a full-stroke LUT.
     *
     * Verifies sensor count consistency, per-sensor peak magnetic field magnitude, per-sensor dynamic span,
     * non-saturation, monotonic collinear sensor peak ordering, monotonic non-folding stroke trajectory, and p95
     * step-size jitter (`<= maxP95JitterPct`).
     *
     * @param lut Pointer to full-stroke LUT entries (`0..RESERVOIR_VOLUME`).
     * @param size Number of entries in @p lut.
     * @param expectedSensorCount Expected number of collinear Hall sensors (`2..MAX_SENSORS`).
     * @param maxP95JitterPct Highest accepted p95 step-size jitter in percent (finite, `> 0`).
     * @return `CalibrationSelfTestResult` detailing pass/fail status and diagnostic metrics.
     */
    CalibrationSelfTestResult validateCalibrationLUT(const PosSensorReading *lut, size_t size,
                                                     uint8_t expectedSensorCount,
                                                     float maxP95JitterPct = MAX_CALIBRATION_P95_JITTER_PCT);
} // namespace PosSensorMath

#endif // POS_SENSOR_MATH_H
