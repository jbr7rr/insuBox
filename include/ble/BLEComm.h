#ifndef BLE_COMM_H
#define BLE_COMM_H

#include <events/EventDispatcher.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/hci.h>

#include <cstdint>
#include <map>

#include <optional>

enum BtState
{
    BT_STATE_DISCONNECTED,
    BT_STATE_CONNECTED,
};

struct BtBluetoothStateChanged
{
    struct bt_conn *conn;
    BtState state;
};

struct BtPassKeyConfirmRequest
{
    struct bt_conn *conn;
    unsigned int passkey;
};

struct BtPassKeyConfirmResponse
{
    struct bt_conn *conn;
    bool accept;
};

class IBLECallback
{
public:
    /**
     * @brief Virtual destructor.
     */
    virtual ~IBLECallback() = default;

    /**
     * @brief Handle a completed BLE connection event.
     *
     * @param conn Zephyr Bluetooth connection handle.
     * @param err HCI status code (0 on success).
     */
    virtual void onConnected(struct bt_conn *conn, uint8_t err) = 0;

    /**
     * @brief Handle a BLE disconnection event.
     *
     * @param conn Zephyr Bluetooth connection handle.
     * @param reason HCI disconnect reason code.
     */
    virtual void onDisconnected(struct bt_conn *conn, uint8_t reason) = 0;

    /**
     * @brief Handle a BLE link security level change.
     *
     * @param conn Zephyr Bluetooth connection handle.
     * @param level New Bluetooth security level.
     * @param err Security error code (`BT_SECURITY_ERR_SUCCESS` on success).
     */
    virtual void onSecurityChanged(struct bt_conn *conn, bt_security_t level, enum bt_security_err err) = 0;

    /**
     * @brief Handle a GATT attribute discovery result.
     *
     * @param conn Zephyr Bluetooth connection handle.
     * @param attr Discovered GATT attribute, or `nullptr` when discovery ends.
     * @param params Discovery parameters passed to `BLEComm::discover()`.
     * @return `BT_GATT_ITER_CONTINUE` to continue discovery or `BT_GATT_ITER_STOP` to stop.
     */
    virtual uint8_t onDiscover(struct bt_conn *conn, const struct bt_gatt_attr *attr,
                               struct bt_gatt_discover_params *params) = 0;

    /**
     * @brief Handle a GATT notification or indication payload.
     *
     * @param conn Zephyr Bluetooth connection handle.
     * @param params Subscription parameters associated with the notification.
     * @param data Pointer to the received payload, or `nullptr` if unsubscribed.
     * @param length Length of the received payload in bytes.
     * @return `BT_GATT_ITER_CONTINUE` to remain subscribed or `BT_GATT_ITER_STOP` to unsubscribe.
     */
    virtual uint8_t onGattChanged(struct bt_conn *conn, struct bt_gatt_subscribe_params *params, const void *data,
                                  uint16_t length) = 0;
};

struct BleConnection
{
    IBLECallback *callback = nullptr;
    struct bt_conn *conn = nullptr;
};

/**
 * @brief Singleton wrapper around the Zephyr BLE stack for C++ services.
 *
 * Bridges static Zephyr Bluetooth callbacks to instance-based `IBLECallback`
 * handlers and publishes connection and pairing events over `EventDispatcher`.
 * Callers retain ownership of passed `BleConnection` and GATT parameter structs.
 */
class BLEComm
{
public:
    /**
     * @brief Initialize the Zephyr BLE stack, register callbacks, and start advertising.
     *
     * @param dispatcher Pointer to the central `EventDispatcher` used for BLE events.
     */
    static void init(EventDispatcher *dispatcher);

    /**
     * @brief Initiate an outgoing BLE connection to a peer device.
     *
     * @param peer Peer Bluetooth LE address.
     * @param connection Caller-owned connection context storing the callback and handle.
     * @return 0 on success, or a negative Zephyr `errno` error code.
     */
    static int connect(bt_addr_le_t &peer, BleConnection *connection);

    /**
     * @brief Disconnect an active BLE connection and clear its stored reference.
     *
     * @param connection Pointer to the `BleConnection` to disconnect.
     */
    static void disconnect(BleConnection *connection);

    /**
     * @brief Start GATT attribute discovery on an active BLE connection.
     *
     * @param connection Active BLE connection context.
     * @param params Caller-owned Zephyr GATT discovery parameters.
     * @return 0 on success, or a negative Zephyr `errno` error code.
     */
    static int discover(BleConnection *connection, struct bt_gatt_discover_params *params);

    /**
     * @brief Subscribe to GATT notifications or indications on an active BLE connection.
     *
     * @param connection Active BLE connection context.
     * @param params Caller-owned Zephyr GATT subscription parameters.
     * @return 0 on success, or a negative Zephyr `errno` error code.
     */
    static int subscribe(BleConnection *connection, struct bt_gatt_subscribe_params *params);

private:
    // For now we set it here, we might want to make this configurable and depend on the device
    struct CompareBtAddr
    {
        bool operator()(const bt_addr_le_t &lhs, const bt_addr_le_t &rhs) const
        {
            return bt_addr_le_cmp(&lhs, &rhs) < 0;
        }
    };

    static EventDispatcher *mDispatcher;
    static std::array<BleConnection *, CONFIG_BT_MAX_CONN> mConnectionsArray;
    static std::array<BleConnection, CONFIG_IB_BT_MAX_CLIENT_CONNECTIONS> mClientConnections;
    static const struct bt_data advertizingData[];
    static const struct bt_le_adv_param advParam;
    static struct k_work advertisingWork;

    static struct k_sem semBtReady;

    static void connected(struct bt_conn *conn, uint8_t err);
    static void disconnected(struct bt_conn *conn, uint8_t reason);
    static void securityChanged(struct bt_conn *conn, bt_security_t level, enum bt_security_err err);
    static void recycled(void);
    static void btReady(int err);

    static struct bt_conn_cb connCallbacks;
    static struct bt_conn_auth_cb connAuthCallbacks;
    static struct bt_conn_auth_info_cb connAuthInfoCallbacks;

    static void authCancel(struct bt_conn *conn);
    static void passkeyConfirm(struct bt_conn *conn, unsigned int passkey);
    static void passkeyDisplay(struct bt_conn *conn, unsigned int passkey);
    static void pairingComplete(struct bt_conn *conn, bool bonded);
    static void pairingFailed(struct bt_conn *conn, enum bt_security_err reason);

    static uint8_t onDiscover(struct bt_conn *conn, const struct bt_gatt_attr *attr,
                              struct bt_gatt_discover_params *params);
    static uint8_t onGattChanged(struct bt_conn *conn, struct bt_gatt_subscribe_params *params, const void *data,
                                 uint16_t length);

    static void onBtPassKeyConfirmResponse(const BtPassKeyConfirmResponse &response);

    static void advertisingWorkHandler(struct k_work *work);

    static void storeConnectionRef(BleConnection *connection);
    static void removeConnectionRef(BleConnection *connection);
    static BleConnection *findStoredConnection(struct bt_conn *conn);
};

#endif // BLE_COMM_H
