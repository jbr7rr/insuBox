#ifndef BLE_SERVICE_MESSAGES_H
#define BLE_SERVICE_MESSAGES_H

#include <ble/BtPairingState.h>
#include <cstdint>

struct bt_conn;

/**
 * @brief Connection state of a BLE link.
 */
enum BtState
{
    BT_STATE_DISCONNECTED,
    BT_STATE_CONNECTED,
};

/**
 * @brief Published when a phone BLE connection is established or closed.
 */
struct BtBluetoothStateChanged
{
    struct bt_conn *conn;
    BtState state;
    uint8_t otherConnections = 0U; ///< Phone links still up, not counting `conn`.
};

/**
 * @brief Request for the user to confirm a BLE passkey on the pump screen.
 */
struct BtPassKeyConfirmRequest
{
    struct bt_conn *conn;
    unsigned int passkey;
};

/**
 * @brief User's accept/reject response to a BLE passkey confirmation request.
 */
struct BtPassKeyConfirmResponse
{
    struct bt_conn *conn;
    bool accept;
};

/**
 * @brief Request to open or close the phone pairing window.
 *
 * Pairing is refused unless the user opened the window on the pump.
 */
struct BtPairingModeRequest
{
    bool enable;
};

/**
 * @brief Request to delete the bonded phone. The pump stops advertising until a phone is paired again.
 */
struct BtForgetPhoneRequest
{
};

/**
 * @brief Progress of the pairing window and of pairing attempts within it.
 */
struct BtPairingStateChanged
{
    BtPairingState state;
    struct bt_conn *conn;  ///< Link the attempt ran on, or `nullptr` for `CLOSED` and `OPEN`.
    uint16_t remainingSec; ///< Seconds until the window closes, 0 when it is closed.
    bool hasBondedPhone;   ///< True if a phone is currently bonded.
};

/**
 * @brief Request to enter or leave BLE flight mode (radio off).
 */
struct BtFlightModeRequest
{
    bool enable{false};    ///< True to turn the radio off, false to re-enable BLE.
    bool fromPhone{false}; ///< True when triggered by the IDS Set Flight Mode command.
};

/**
 * @brief Request that `BLEComm` publish its current flight mode state (e.g. after HMI init).
 */
struct BtFlightModeStatusRequest
{
};

/**
 * @brief Published whenever BLE flight mode changes or is queried.
 */
struct BtFlightModeStateChanged
{
    bool enabled{false};   ///< True while BLE advertising, pairing, and connections are disabled.
    bool fromPhone{false}; ///< True when the transition to enabled came from the phone.
};

#endif // BLE_SERVICE_MESSAGES_H
