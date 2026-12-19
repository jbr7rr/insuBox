#ifndef POS_SENSOR_MATH_H
#define POS_SENSOR_MATH_H

#include <cstddef>
#include <cstdint>
#include <optional>

// Y is disregarded, as it has a very low signal
struct PosSensorReading
{
    uint16_t x1;
    uint16_t z1;
    uint16_t x2;
    uint16_t z2;
};

namespace PosSensorMath
{
    constexpr float GAUSS_OFFSET = 2000.0f;
    constexpr float GAUSS_SCALE = 10.0f;
    constexpr float SOFT_NORM_RADIUS_GAUSS = 100.0f;
    constexpr uint16_t SCALED_MAX = 40000;
    constexpr int32_t MICRO_GAUSS_PER_GAUSS = 1000000;

    /**
     * @brief Converts a Zephyr sensor_value (val1 integer Gauss, val2 micro-Gauss)
     *        into a 0..40000 scaled value with 0.1 Gauss resolution.
     */
    uint16_t transformGaussToScaled(int32_t val1, int32_t val2);

    /**
     * @brief Computes the squared 4D Euclidean distance between two scaled readings.
     */
    float sensorDistanceSquared(const PosSensorReading &a, const PosSensorReading &b);

    /**
     * @brief Computes the 4D Euclidean distance between two scaled readings.
     */
    float sensorDistance(const PosSensorReading &a, const PosSensorReading &b);

    /**
     * @brief Smooths interior LUT entries with a symmetric [0.3, 0.4, 0.3] kernel
     *        while keeping endpoints unshifted. Returns false if invalid or any entry is all-zero.
     */
    bool smoothLUT(PosSensorReading *lut, size_t size);

    /**
     * @brief Estimates plunger position from a LUT using nearest-point lookup followed
     *        by clamped orthogonal projection onto adjacent LUT segments in soft-normalized
     *        per-sensor 2D vector space f(b) = b / (||b|| + R0) for radial/thermal robustness.
     */
    std::optional<float> interpolateLUTPosition(const PosSensorReading *lut, size_t size,
                                                const PosSensorReading &sample);
}

#endif // POS_SENSOR_MATH_H
