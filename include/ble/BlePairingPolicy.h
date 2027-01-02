#ifndef BLE_PAIRING_POLICY_H
#define BLE_PAIRING_POLICY_H

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <sys/types.h>

/**
 * @brief Rules for who may reach the pump over BLE, kept free of Zephyr calls so they can be unit-tested.
 */
namespace ble_pairing_policy
{
    inline constexpr const char *FLIGHT_MODE_SETTING_KEY = "ib/ble/flight_mode";

    enum class AdvertisingMode : uint8_t
    {
        OFF,         ///< Silent.
        KNOWN_PHONE, ///< Not discoverable; only the bonded phone may connect.
        PAIRING      ///< Discoverable and open to new phones.
    };

    /**
     * @brief Decide how the pump should advertise.
     *
     * @param pairingOpen True while the user keeps the pairing window open.
     * @param hasBond True if a phone is bonded.
     * @param connectedPhones Number of phone links currently up.
     * @param maxPhones Number of phone links supported at once.
     * @param flightMode True while BLE flight mode (radio off) is active.
     * @return Advertising mode to apply.
     */
    constexpr AdvertisingMode advertisingMode(bool pairingOpen, bool hasBond, size_t connectedPhones, size_t maxPhones,
                                              bool flightMode = false)
    {
        if (flightMode || connectedPhones >= maxPhones)
        {
            return AdvertisingMode::OFF;
        }
        if (pairingOpen)
        {
            return AdvertisingMode::PAIRING;
        }
        return (hasBond && connectedPhones == 0U) ? AdvertisingMode::KNOWN_PHONE : AdvertisingMode::OFF;
    }

    /**
     * @brief Decide whether a device that just connected may stay.
     *
     * Backs up the controller's accept list, which not every controller applies.
     *
     * @param pairingOpen True while the pairing window is open.
     * @param isBonded True if the device's identity address is bonded.
     * @param flightMode True while BLE flight mode (radio off) is active.
     * @return True if the link may stay up.
     */
    constexpr bool mayConnect(bool pairingOpen, bool isBonded, bool flightMode = false)
    {
        return !flightMode && (pairingOpen || isBonded);
    }

    /**
     * @brief Decide whether a pairing procedure may start.
     *
     * @param pairingOpen True while the pairing window is open.
     * @param isPeripheral True if the pump is the peripheral, i.e. the peer is a phone.
     * @param flightMode True while BLE flight mode (radio off) is active.
     * @return True if pairing may proceed. Links the pump opened itself are not subject to the window.
     */
    constexpr bool mayPair(bool pairingOpen, bool isPeripheral, bool flightMode = false)
    {
        return !flightMode && (pairingOpen || !isPeripheral);
    }

    /**
     * @brief Decode a persisted 1-byte flight mode flag from Zephyr settings, failing closed on bad values or errors.
     *
     * Zephyr's `settings_zms_load_one()` returns `0` when the key is absent (fresh flash). A negative error (including
     * `-ENOENT` for a key whose value could not be read) or an unexpected length/value fails closed to radio-off.
     *
     * @param length Return value of `settings_load_one()` (bytes read or negative errno).
     * @param value Byte read when @p length is 1.
     * @return True if flight mode must be active (radio off), false only for absent key (`0`) or explicit `0`.
     */
    constexpr bool decodeFlightModeSetting(ssize_t length, uint8_t value)
    {
        if (length == 0)
        {
            return false;
        }
        if (length == 1 && value == 0U)
        {
            return false;
        }
        return true;
    }

    /**
     * @brief Decide whether the pump asks a phone that just connected to secure the link.
     *
     * Only a phone that should still have its key is asked. Android shows an extra "pair?" prompt when the
     * request reaches a phone without a key, so while the pairing window is open the phone starts by itself.
     *
     * @param pairingOpen True while the pairing window is open.
     * @param isBonded True if the device's identity address is bonded.
     * @return True if the pump should send a security request.
     */
    constexpr bool shouldRequestSecurity(bool pairingOpen, bool isBonded)
    {
        return isBonded && !pairingOpen;
    }
} // namespace ble_pairing_policy

#endif // BLE_PAIRING_POLICY_H
