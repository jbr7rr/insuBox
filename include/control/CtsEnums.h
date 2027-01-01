#ifndef CTS_ENUMS_H
#define CTS_ENUMS_H

#include <cstdint>
#include <zephyr/sys/util_macro.h>

/**
 * @brief Adjust-reason bits for the Current Time characteristic (CTS 1.1 §3.1.1.4).
 */
enum class CtsAdjustReason : uint8_t
{
    NONE = 0x00U,
    MANUAL_TIME_UPDATE = BIT(0),
    EXTERNAL_REFERENCE_TIME_UPDATE = BIT(1),
    CHANGE_OF_TIME_ZONE = BIT(2),
    CHANGE_OF_DST_OFFSET = BIT(3)
};

/**
 * @brief Common Profile and Service Error Codes used by the Current Time Service (CTS 1.1 §1.6).
 */
enum class CtsAttError : uint8_t
{
    DATA_FIELD_IGNORED = 0x80U
};

#endif // CTS_ENUMS_H
