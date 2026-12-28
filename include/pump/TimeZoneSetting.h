#ifndef TIME_ZONE_SETTING_H
#define TIME_ZONE_SETTING_H

#include <cstdint>
#include <utils/LocalTime.h>

enum class TimeZoneSource : uint8_t
{
    NOT_SET = 0U, ///< Never chosen: the pump does not deliver
    PLACE,        ///< Chosen from the list, daylight saving time is automatic
    OTHER,        ///< Offset set by hand
    PHONE         ///< Offsets taken over from the phone
};

/**
 * @brief Offsets reported by the phone: standard time and the daylight saving time that applies right now.
 */
struct PhoneTimeZone
{
    int16_t standardOffsetMinutes{0};
    int16_t dstOffsetMinutes{0};

    /**
     * @brief Get the offset from UTC that the phone uses now.
     *
     * @return Offset in minutes.
     */
    int16_t totalMinutes() const
    {
        return static_cast<int16_t>(standardOffsetMinutes + dstOffsetMinutes);
    }

    /**
     * @brief Check that the offsets are multiples of 15 minutes and exist somewhere on Earth.
     *
     * @return True if the pump can use them.
     */
    bool isValid() const;

    /// Same offsets.
    bool operator==(const PhoneTimeZone &other) const
    {
        return standardOffsetMinutes == other.standardOffsetMinutes && dstOffsetMinutes == other.dstOffsetMinutes;
    }
};

/**
 * @brief The time zone of the pump.
 */
struct TimeZoneSetting
{
    TimeZoneSource source{TimeZoneSource::NOT_SET};
    uint8_t placeIndex{0U};      ///< Index in `TIME_ZONE_PLACES`, only for `PLACE`
    PhoneTimeZone offsets{};     ///< Only for `OTHER` and `PHONE`
    bool confirmPhoneZone{true}; ///< Ask the user before a new time zone from the phone is used

    /**
     * @brief Check that the setting can be used.
     *
     * @return False if it was never set or holds an unknown place or offset.
     */
    bool isValid() const;

    /**
     * @brief Get the offset and the daylight saving time rule.
     *
     * @return Time zone; UTC if the setting is not valid.
     */
    TimeZone zone() const;

    /**
     * @brief Check whether both settings are the same time zone. Ignores `confirmPhoneZone`.
     *
     * @param other Setting to compare with.
     * @return True if local time is the same.
     */
    bool isSameZone(const TimeZoneSetting &other) const
    {
        return source == other.source && placeIndex == other.placeIndex && offsets == other.offsets;
    }
};

#endif // TIME_ZONE_SETTING_H
