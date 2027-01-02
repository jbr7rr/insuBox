#ifndef BLE_COMM_H
#define BLE_COMM_H

#include <ble/BleServiceMessages.h>
#include <events/EventDispatcher.h>
#include <utils/mutex.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/hci.h>

#include <array>
#include <cstdint>

/**
 * @brief Singleton manager for the Zephyr BLE stack, connections, pairing, and bonds.
 *
 * Owns stack initialization, advertising, pairing window policy, and phone link lifecycle,
 * and publishes connection and pairing events over `EventDispatcher`. GATT transport stays
 * in each domain service (e.g. `ControlService` and future `CgmService`).
 *
 * Phone access follows `ble_pairing_policy`: the pump is silent without a bond,
 * reachable only by the bonded phone afterwards, and open to a new phone only
 * while the user keeps the pairing window open.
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

private:
    static EventDispatcher *mDispatcher;
    static std::array<struct bt_conn *, CONFIG_IB_BT_MAX_CLIENT_CONNECTIONS> mClientConnections;
    static std::array<int64_t, CONFIG_IB_BT_MAX_CLIENT_CONNECTIONS> mSecureDeadlinesMs;
    static struct k_work advertisingWork;
    static struct k_work replacePhoneWork;
    static struct k_work forgetPhoneWork;
    static struct k_work flightModeWork;
    static struct k_work btEnabledWork;
    static struct k_work_delayable btDisableWork;
    static struct k_work_delayable pairingWindowWork;
    static struct k_work_delayable linkCheckWork;
    static utils::mutex mConnectionsMutex;
    static atomic_t mPairingOpen;
    static atomic_t mFlightMode;
    static atomic_t mRequestedFlightMode;
    static atomic_t mFlightModeFromPhone;
    static atomic_t mAsyncEnabling;
    static atomic_t mBtReadyErr;
    static atomic_t mAdvertisingRetry;
    static bool mSettingsLoadedOnce;
    static bt_addr_le_t mPairedPhone;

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

    static enum bt_security_err pairingAccept(struct bt_conn *conn, const struct bt_conn_pairing_feat *feat);

    static void onBtPassKeyConfirmResponse(const BtPassKeyConfirmResponse &response);
    static void onBtPairingModeRequest(const BtPairingModeRequest &request);
    static void onBtForgetPhoneRequest(const BtForgetPhoneRequest &request);
    static void onBtFlightModeRequest(const BtFlightModeRequest &request);
    static void onBtFlightModeStatusRequest(const BtFlightModeStatusRequest &request);

    static void initWork();
    static void subscribeEvents();
    static void loadFlightModeSetting();
    static void finishBluetoothEnable();
    static bool enableBluetoothSync();
    static void disableBluetooth();
    static void advertisingWorkHandler(struct k_work *work);
    static void replacePhoneWorkHandler(struct k_work *work);
    static void forgetPhoneWorkHandler(struct k_work *work);
    static void flightModeWorkHandler(struct k_work *work);
    static void btEnabledWorkHandler(struct k_work *work);
    static void btDisableWorkHandler(struct k_work *work);
    static void pairingWindowWorkHandler(struct k_work *work);
    static void linkCheckWorkHandler(struct k_work *work);
    static void disconnectAllClients();
    static void publishFlightModeState(bool enabled, bool fromPhone);

    static bool acceptClient(struct bt_conn *conn);
    static bool removeClient(struct bt_conn *conn);
    static bool isClient(struct bt_conn *conn);
    static size_t clientCount();
    static void setSecureDeadline(struct bt_conn *conn, k_timeout_t timeout);
    static void expireUnsecuredClients();
    static void publishPairingState(BtPairingState state, struct bt_conn *conn);
    static int fillAcceptList();
};

#endif // BLE_COMM_H
