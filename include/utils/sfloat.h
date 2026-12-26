#ifndef SFLOAT_H
#define SFLOAT_H

#include <cstdint>

/**
 * @brief IEEE-11073 16-bit SFLOAT value encoder and decoder.
 */
class SFloat
{
public:
    /**
     * @brief Default-construct an uninitialized SFloat (raw value 0).
     */
    SFloat() = default;

    /**
     * @brief Construct an SFloat by encoding a standard single-precision float.
     *
     * @param value Floating-point value to encode.
     */
    explicit SFloat(float value);

    /**
     * @brief Construct an SFloat from a raw IEEE-11073 16-bit representation.
     *
     * @param rawValue Raw 16-bit SFLOAT word.
     */
    explicit SFloat(uint16_t rawValue);

    /**
     * @brief Decode this SFloat to a single-precision floating-point value.
     *
     * @return Decoded `float` value (including NaN / +/-Inf for special IEEE-11073 codes).
     */
    float toFloat() const;

    /**
     * @brief Return the underlying raw 16-bit IEEE-11073 SFLOAT word.
     *
     * @return Raw `uint16_t` representation.
     */
    uint16_t value() const;

private:
    uint16_t val;

    static uint16_t sfloatFromFloat(float value);
    static uint16_t encode(uint8_t exponent, uint16_t mantissa);
};

#endif // SFLOAT_H
