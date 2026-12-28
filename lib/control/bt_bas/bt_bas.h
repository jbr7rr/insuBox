#ifndef BT_BAS_H
#define BT_BAS_H

#include <power/PowerServiceMessages.h>

/**
 * @brief Battery Service that needs a paired phone, as the Insulin Delivery Profile (6.1) recommends.
 *
 * @details Zephyr's own Battery Service can be read without pairing.
 */
namespace bt_bas
{
    /**
     * @brief Update the battery level and notify a subscribed phone when it changed.
     *
     * @param status Battery status. Without a valid measurement, reading the level is refused.
     */
    void update(const BatteryStatus &status);
} // namespace bt_bas

#endif // BT_BAS_H
