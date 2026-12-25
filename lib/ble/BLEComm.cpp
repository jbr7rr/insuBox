#include <ble/BLEComm.h>

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/hci.h>
#include <zephyr/settings/settings.h>

#define LOG_LEVEL LOG_LEVEL_DBG
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_ble);

EventDispatcher *BLEComm::mDispatcher = nullptr;
std::array<BleConnection *, CONFIG_BT_MAX_CONN> BLEComm::mConnectionsArray = {};
std::array<BleConnection, CONFIG_IB_BT_MAX_CLIENT_CONNECTIONS> BLEComm::mClientConnections = {};

const struct bt_data BLEComm::advertizingData[] = {
    BT_DATA_BYTES(BT_DATA_FLAGS, (BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR)),
    BT_DATA_BYTES(BT_DATA_GAP_APPEARANCE, BT_BYTES_LIST_LE16(BT_APPEARANCE_GENERIC_INSULIN_PUMP)),
    BT_DATA_BYTES(BT_DATA_UUID16_ALL, BT_UUID_16_ENCODE(BT_UUID_IDS_VAL), BT_UUID_16_ENCODE(BT_UUID_CTS_VAL),
                  BT_UUID_16_ENCODE(BT_UUID_DIS_VAL)),
    BT_DATA(BT_DATA_NAME_COMPLETE, CONFIG_BT_DEVICE_NAME, sizeof(CONFIG_BT_DEVICE_NAME) - 1)};

const struct bt_le_adv_param BLEComm::advParam =
    *BT_LE_ADV_PARAM(BT_LE_ADV_OPT_CONN, BT_GAP_ADV_SLOW_INT_MIN, BT_GAP_ADV_SLOW_INT_MAX, NULL);

struct k_work BLEComm::advertisingWork;

K_SEM_DEFINE(BLEComm::semBtReady, 0, 1);

namespace
{
    static struct bt_conn_le_create_param *create_param = BT_CONN_LE_CREATE_CONN;
    static struct bt_le_conn_param *param = BT_LE_CONN_PARAM_DEFAULT;
}

struct bt_conn_cb BLEComm::connCallbacks = {
    .connected = connected,
    .disconnected = disconnected,
    .recycled = recycled,
    .security_changed = securityChanged,
};

struct bt_conn_auth_cb BLEComm::connAuthCallbacks = {
    .passkey_display = passkeyDisplay,
    .passkey_confirm = passkeyConfirm,
    .cancel = authCancel,
};

struct bt_conn_auth_info_cb BLEComm::connAuthInfoCallbacks = {
    .pairing_complete = pairingComplete,
    .pairing_failed = pairingFailed,
};

int BLEComm::connect(bt_addr_le_t &peer, BleConnection *connection)
{
    if (connection == nullptr || connection->callback == nullptr)
    {
        return -EINVAL;
    }
    int err = bt_conn_le_create(&peer, create_param, param, &connection->conn);
    if (err)
    {
        LOG_ERR("Connect failed (err %d)", err);
        return err;
    }
    // Save the connection object to the connection map
    storeConnectionRef(connection);
    return err;
}

void BLEComm::disconnect(BleConnection *connection)
{
    LOG_DBG("Disconnecting");
    if (connection == nullptr)
    {
        return;
    }
    bt_conn_disconnect(connection->conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
}

int BLEComm::discover(BleConnection *connection, struct bt_gatt_discover_params *params)
{
    if (connection == nullptr || connection->conn == nullptr || params == nullptr)
    {
        LOG_ERR("Connection or params is null");
        return -EINVAL;
    }
    if (params->func == nullptr)
    {
        params->func = onDiscover;
    }
    return bt_gatt_discover(connection->conn, params);
}

uint8_t BLEComm::onDiscover(struct bt_conn *conn, const struct bt_gatt_attr *attr,
                            struct bt_gatt_discover_params *params)
{
    auto connection = findStoredConnection(conn);
    if (connection != nullptr && connection->callback != nullptr)
    {
        return connection->callback->onDiscover(conn, attr, params);
    }
    else
    {
        return BT_GATT_ITER_STOP;
    }
}

int BLEComm::subscribe(BleConnection *connection, struct bt_gatt_subscribe_params *params)
{
    if (connection == nullptr || connection->conn == nullptr || params == nullptr)
    {
        LOG_ERR("Connection or params is null");
        return -EINVAL;
    }
    if (params->notify == nullptr)
    {
        params->notify = onGattChanged;
    }
    return bt_gatt_subscribe(connection->conn, params);
}

uint8_t BLEComm::onGattChanged(struct bt_conn *conn, struct bt_gatt_subscribe_params *params, const void *data,
                               uint16_t length)
{
    LOG_DBG("Gatt changed");
    auto connection = findStoredConnection(conn);
    if (connection != nullptr && connection->callback != nullptr)
    {
        connection->callback->onGattChanged(conn, params, data, length);
    }
    else
    {
        LOG_ERR("Connection object not found");
    }
    if (!data)
    {
        return BT_GATT_ITER_STOP;
    }
    return BT_GATT_ITER_CONTINUE;
}

void BLEComm::connected(struct bt_conn *conn, uint8_t err)
{
    if (err)
    {
        LOG_ERR("Connection failed (err %u)", err);
        return;
    }

    char addr[BT_ADDR_LE_STR_LEN];
    bt_addr_le_to_str(bt_conn_get_dst(conn), addr, sizeof(addr));
    LOG_INF("Connected to %s", addr);

    auto connection = findStoredConnection(conn);
    if (connection)
    {
        if (connection->callback)
        {
            connection->callback->onConnected(conn, err);
        }

        if (mDispatcher)
        {
            mDispatcher->dispatch<BtBluetoothStateChanged>({conn, BtState::BT_STATE_CONNECTED});
        }
        return;
    }

    LOG_INF("Connection object not found, registering as new client connection");

    for (auto &clientConnection : mClientConnections)
    {
        if (clientConnection.conn != nullptr)
        {
            continue;
        }

        clientConnection.conn = conn;
        storeConnectionRef(&clientConnection);
        LOG_INF("Connection object stored");

        if (mDispatcher)
        {
            mDispatcher->dispatch<BtBluetoothStateChanged>({conn, BtState::BT_STATE_CONNECTED});
        }
        return;
    }

    LOG_ERR("No free client connection object found, disconnecting");
    bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
}

void BLEComm::disconnected(struct bt_conn *conn, uint8_t reason)
{
    char addr[BT_ADDR_LE_STR_LEN];
    bt_addr_le_to_str(bt_conn_get_dst(conn), addr, sizeof(addr));
    LOG_INF("Disconnected (reason 0x%02x), dst: %s", reason, addr);
    auto connection = findStoredConnection(conn);
    if (connection != nullptr && connection->callback != nullptr)
    {
        connection->callback->onDisconnected(conn, reason);
    }

    if (connection != nullptr)
    {
        LOG_DBG("Removing connection object from map");
        removeConnectionRef(connection);
    }
    k_work_submit(&advertisingWork);
    // Emit event to dispatcher
    if (mDispatcher)
    {
        mDispatcher->dispatch<BtBluetoothStateChanged>({conn, BtState::BT_STATE_DISCONNECTED});
    }
}

void BLEComm::securityChanged(struct bt_conn *conn, bt_security_t level, enum bt_security_err err)
{
    if (!err)
    {
        LOG_INF("Security changed: level %u", level);
    }
    else
    {
        LOG_ERR("Security failed: level %u, err %d", level, err);
        // Check if we have the device in bond memory, if so delete
        int err = bt_unpair(BT_ID_DEFAULT, bt_conn_get_dst(conn));
        if (err)
        {
            LOG_ERR("Failed to unpair device: %d", err);
        }
    }

    auto connection = findStoredConnection(conn);
    if (connection != nullptr && connection->callback != nullptr)
    {
        connection->callback->onSecurityChanged(conn, level, err);
    }
}

void BLEComm::recycled(void)
{
    // k_work_submit(&advertisingWork);
}

void BLEComm::btReady(int err)
{
    if (err != 0)
    {
        LOG_ERR("Bluetooth failed to initialise: %d", err);
        // TODO: Handle errors
    }

    k_sem_give(&semBtReady);
}

void BLEComm::init(EventDispatcher *dispatcher)
{
    mDispatcher = dispatcher;

    if (mDispatcher)
    {
        if (!mDispatcher->subscribe<BtPassKeyConfirmResponse>(BLEComm::onBtPassKeyConfirmResponse))
        {
            LOG_ERR("BLEComm failed to subscribe to BtPassKeyConfirmResponse");
        }
    }

    k_work_init(&advertisingWork, advertisingWorkHandler);

    LOG_INF("Bluetooth initialising");
    int err = 0;

    err = bt_conn_auth_cb_register(&connAuthCallbacks);
    if (err)
    {
        LOG_ERR("Failed to register auth callback: %d", err);
    }

    err = bt_conn_auth_info_cb_register(&connAuthInfoCallbacks);
    if (err)
    {
        LOG_ERR("Failed to register auth info callback: %d", err);
    }

    err = bt_enable(btReady);
    if (err)
    {
        LOG_ERR("Bluetooth enable failed: %d", err);
        return;
    }

    k_sem_take(&semBtReady, K_FOREVER);

    if (IS_ENABLED(CONFIG_SETTINGS))
    {
        settings_load();
    }
    LOG_DBG("Bluetooth initialized");

    bt_conn_cb_register(&connCallbacks);

    k_work_submit(&advertisingWork);
}

void BLEComm::authCancel(struct bt_conn *conn)
{
    char addr[BT_ADDR_LE_STR_LEN];

    bt_addr_le_to_str(bt_conn_get_dst(conn), addr, sizeof(addr));

    LOG_DBG("Pairing cancelled: %s", addr);
}

void BLEComm::passkeyConfirm(struct bt_conn *conn, unsigned int passkey)
{
    char addr[BT_ADDR_LE_STR_LEN];

    bt_addr_le_to_str(bt_conn_get_dst(conn), addr, sizeof(addr));

    LOG_DBG("Passkey for %s: %06u", addr, passkey);

    if (mDispatcher)
    {
        mDispatcher->dispatch<BtPassKeyConfirmRequest>({conn, passkey});
    }
}

void BLEComm::passkeyDisplay(struct bt_conn *conn, unsigned int passkey)
{
    char addr[BT_ADDR_LE_STR_LEN];

    bt_addr_le_to_str(bt_conn_get_dst(conn), addr, sizeof(addr));

    LOG_DBG("Passkey for %s: %06u", addr, passkey);
}

void BLEComm::pairingComplete(struct bt_conn *conn, bool bonded)
{
    LOG_INF("Pairing complete, bonded: %d", bonded);
}

void BLEComm::pairingFailed(struct bt_conn *conn, enum bt_security_err reason)
{
    LOG_ERR("Pairing failed: %d", reason);
}

void BLEComm::onBtPassKeyConfirmResponse(const BtPassKeyConfirmResponse &response)
{
    int err = 0;
    if (response.accept)
    {
        err = bt_conn_auth_passkey_confirm(response.conn);
        if (err)
        {
            LOG_ERR("Failed to confirm passkey.");
        }
    }
    else
    {
        err = bt_conn_auth_cancel(response.conn);
        if (err)
        {
            LOG_ERR("Failed to cancel pairing.");
        }
    }
}

void BLEComm::advertisingWorkHandler(struct k_work *work)
{
    // Check if there is a free client connection
    for (auto &clientConnection : mClientConnections)
    {
        if (clientConnection.conn == nullptr)
        {
            LOG_INF("Starting advertising");
            int err = bt_le_adv_start(&advParam, advertizingData, ARRAY_SIZE(advertizingData), NULL, 0);
            if (err)
            {
                LOG_WRN("Advertising failed to start (ret %d)", err);
            }
            break;
        }
    }
}

void BLEComm::storeConnectionRef(BleConnection *connection)
{
    for (auto &storedConnection : mConnectionsArray)
    {
        if (storedConnection == nullptr)
        {
            storedConnection = connection;
            bt_conn_ref(connection->conn);
            return;
        }
    }
}
void BLEComm::removeConnectionRef(BleConnection *connection)
{
    for (auto &storedConnection : mConnectionsArray)
    {
        if (storedConnection == connection)
        {
            bt_conn_unref(storedConnection->conn);
            storedConnection->conn = nullptr;
            storedConnection = nullptr;
            LOG_DBG("Connection object removed from map");
            return;
        }
    }
}
BleConnection *BLEComm::findStoredConnection(struct bt_conn *conn)
{
    for (auto &connection : mConnectionsArray)
    {
        if (connection != nullptr && connection->conn == conn)
        {
            return connection;
        }
    }
    return nullptr;
}
