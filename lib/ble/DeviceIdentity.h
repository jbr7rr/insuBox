#ifndef DEVICE_IDENTITY_H
#define DEVICE_IDENTITY_H

#include <array>
#include <cstddef>
#include <cstdint>

/**
 * @brief Serial number and System ID for the Device Information Service, derived from the chip's unique ID.
 */
namespace device_identity
{
    constexpr size_t MAX_ID_LENGTH = 8U;
    constexpr size_t SERIAL_LENGTH = 3U + 2U * MAX_ID_LENGTH + 1U; ///< "IB-", hexadecimal ID and terminator.

    /**
     * @brief Format the serial number.
     *
     * @param id Unique chip ID.
     * @param length Number of bytes in @p id, at most `MAX_ID_LENGTH`.
     * @return Text such as "IB-0123456789ABCDEF", or an empty string when the ID is missing or too long.
     */
    std::array<char, SERIAL_LENGTH> serialNumber(const uint8_t *id, size_t length);

    /**
     * @brief Make the 40-bit manufacturer part of the System ID.
     *
     * @param id Unique chip ID.
     * @param length Number of bytes in @p id, at most `MAX_ID_LENGTH`.
     * @return The last five bytes of the ID, or 0 when the ID is missing or too long.
     */
    uint64_t systemIdentifier(const uint8_t *id, size_t length);

    /**
     * @brief Read the chip ID and hand both values to the Device Information Service.
     *
     * @return 0 on success, or a negative `errno`.
     */
    int publish();
} // namespace device_identity

#endif // DEVICE_IDENTITY_H
