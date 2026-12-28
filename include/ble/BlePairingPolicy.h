#ifndef BLE_PAIRING_POLICY_H
#define BLE_PAIRING_POLICY_H

#include <cstddef>
#include <cstdint>

/**
 * @brief Rules for who may reach the pump over BLE, kept free of Zephyr calls so they can be unit-tested.
 */
namespace ble_pairing_policy
{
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
     * @return Advertising mode to apply.
     */
    constexpr AdvertisingMode advertisingMode(bool pairingOpen, bool hasBond, size_t connectedPhones, size_t maxPhones)
    {
        if (connectedPhones >= maxPhones)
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
     * @return True if the link may stay up.
     */
    constexpr bool mayConnect(bool pairingOpen, bool isBonded)
    {
        return pairingOpen || isBonded;
    }

    /**
     * @brief Decide whether a pairing procedure may start.
     *
     * @param pairingOpen True while the pairing window is open.
     * @param isPeripheral True if the pump is the peripheral, i.e. the peer is a phone.
     * @return True if pairing may proceed. Links the pump opened itself are not subject to the window.
     */
    constexpr bool mayPair(bool pairingOpen, bool isPeripheral)
    {
        return pairingOpen || !isPeripheral;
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
