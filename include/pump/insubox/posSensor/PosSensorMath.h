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

    static constexpr PosSensorReading fromTwoSensors(uint16_t x1, uint16_t z1, uint16_t x2, uint16_t z2)
    {
        return {{{{x1, z1}, {x2, z2}, {0, 0}}}, 2};
    }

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

    /**
     * @brief Byte size of the compact NVS LUT representation: 1-byte sensorCount header
     *        followed by lutEntries * sensorCount packed MagAxisPair records (no unused slots).
     */
    constexpr size_t packedLutByteSize(size_t lutEntries, size_t sensorCount)
    {
        return 1U + (lutEntries * sensorCount * sizeof(MagAxisPair));
    }

    /**
     * @brief Validates sensorCount (1..MAX_SENSORS) and checks all active X/Z channels are <= SCALED_MAX.
     */
    bool isValidReading(const PosSensorReading &reading);

    /**
     * @brief Converts a Zephyr sensor_value (val1 integer Gauss, val2 micro-Gauss)
     *        into a 0..40000 scaled value with 0.1 Gauss resolution.
     */
    uint16_t transformGaussToScaled(int32_t val1, int32_t val2);

    /**
     * @brief Computes the squared 2*N-dimensional Euclidean distance between two scaled readings.
     * @return Squared distance on success, or std::nullopt if sensor counts are invalid or mismatched.
     */
    std::optional<float> sensorDistanceSquared(const PosSensorReading &a, const PosSensorReading &b);

    /**
     * @brief Computes the 2*N-dimensional Euclidean distance between two scaled readings.
     * @return Euclidean distance on success, or std::nullopt if sensor counts are invalid or mismatched.
     */
    std::optional<float> sensorDistance(const PosSensorReading &a, const PosSensorReading &b);

    /**
     * @brief Smooths interior LUT entries with a symmetric [0.3, 0.4, 0.3] kernel
     *        while keeping endpoints unshifted. Returns false if invalid, mismatched sensor counts,
     *        or any entry is all-zero.
     */
    bool smoothLUT(PosSensorReading *lut, size_t size);

    /**
     * @brief Packs a validated LUT into a compact NVS buffer (1-byte sensorCount + active MagAxisPairs).
     */
    bool packLUT(const PosSensorReading *lut, size_t lutEntries, uint8_t sensorCount, uint8_t *outBuf,
                 size_t outBufSize);

    /**
     * @brief Unpacks and validates every entry of a compact NVS LUT buffer into lut[0..lutEntries-1].
     */
    bool unpackLUT(const uint8_t *inBuf, size_t inBufSize, uint8_t expectedSensorCount, PosSensorReading *lut,
                   size_t lutEntries);

    /**
     * @brief Estimates plunger position from an N-sensor LUT (N = 2 or 3) using nearest-point lookup
     *        followed by clamped orthogonal projection onto adjacent LUT segments in soft-normalized
     *        per-sensor 2D vector space f(b) = b / (||b|| + R0) for radial/thermal robustness.
     */
    std::optional<float> interpolateLUTPosition(const PosSensorReading *lut, size_t size,
                                                const PosSensorReading &sample);
} // namespace PosSensorMath

#endif // POS_SENSOR_MATH_H
