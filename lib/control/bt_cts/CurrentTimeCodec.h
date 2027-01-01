#ifndef CURRENT_TIME_CODEC_H
#define CURRENT_TIME_CODEC_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <optional>

/**
 * @brief Conversion between Unix time and the CTS "Current Time" value (0x2A2B).
 */
namespace bt_cts
{
    constexpr size_t CURRENT_TIME_LEN = 10U;
    constexpr uint16_t MIN_YEAR = 2025U;
    constexpr uint16_t MAX_YEAR = 2099U;

    using CurrentTimeValue = std::array<uint8_t, CURRENT_TIME_LEN>;

    /**
     * @brief Encode a Unix time as a CTS Current Time value.
     *
     * @param time Unix time in seconds (UTC or local wall-clock seconds, depending on caller).
     * @param adjustReason CTS Adjust Reason bitfield (CTS 1.1 §3.1.1.4).
     * @return Encoded value, or `std::nullopt` if the time cannot be converted.
     */
    std::optional<CurrentTimeValue> encodeCurrentTime(time_t time, uint8_t adjustReason = 0U);

    /**
     * @brief Decode and range-check a CTS Current Time value.
     *
     * The day of week and the 1/256 s fraction are ignored; the date decides the weekday.
     *
     * @param data Received bytes.
     * @param len Number of received bytes, must be `CURRENT_TIME_LEN`.
     * @return Unix time in seconds, or `std::nullopt` if the value is malformed or not a real date.
     */
    std::optional<time_t> decodeCurrentTime(const uint8_t *data, size_t len);
} // namespace bt_cts

#endif // CURRENT_TIME_CODEC_H
