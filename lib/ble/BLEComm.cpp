#include "DeviceIdentity.h"
#include <ble/BLEComm.h>
#include <ble/BlePairingPolicy.h>

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/hci.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/atomic.h>

#define LOG_LEVEL LOG_LEVEL_DBG
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_ble);

EventDispatcher *BLEComm::mDispatcher = nullptr;
std::array<struct bt_conn *, CONFIG_IB_BT_MAX_CLIENT_CONNECTIONS> BLEComm::mClientConnections = {};

std::array<int64_t, CONFIG_IB_BT_MAX_CLIENT_CONNECTIONS> BLEComm::mSecureDeadlinesMs = {};
struct k_work BLEComm::advertisingWork;
struct k_work BLEComm::replacePhoneWork;
struct k_work BLEComm::forgetPhoneWork;
struct k_work BLEComm::flightModeWork;
struct k_work BLEComm::btEnabledWork;
struct k_work_delayable BLEComm::btDisableWork;
struct k_work_delayable BLEComm::pairingWindowWork;
struct k_work_delayable BLEComm::linkCheckWork;
utils::mutex BLEComm::mConnectionsMutex;
atomic_t BLEComm::mPairingOpen = ATOMIC_INIT(0);
atomic_t BLEComm::mFlightMode = ATOMIC_INIT(0);
atomic_t BLEComm::mRequestedFlightMode = ATOMIC_INIT(0);
atomic_t BLEComm::mFlightModeFromPhone = ATOMIC_INIT(0);
atomic_t BLEComm::mAsyncEnabling = ATOMIC_INIT(0);
atomic_t BLEComm::mBtReadyErr = ATOMIC_INIT(0);
atomic_t BLEComm::mAdvertisingRetry = ATOMIC_INIT(0);
bool BLEComm::mSettingsLoadedOnce = false;
bt_addr_le_t BLEComm::mPairedPhone = {};

K_SEM_DEFINE(BLEComm::semBtReady, 0, 1);

namespace
{
    // Fallback delay before forcing bt_disable() if a disconnecting peer does not acknowledge termination.
    constexpr k_timeout_t FLIGHT_MODE_DISABLE_GRACE = K_MSEC(500);
    // Let the "pairing failed" reply reach the phone before the link is closed.
    constexpr k_timeout_t FAILED_LINK_GRACE = K_MSEC(500);
    constexpr k_timeout_t UNSECURED_LINK_TIMEOUT = K_SECONDS(CONFIG_IB_BT_UNSECURED_LINK_TIMEOUT_SEC);
    constexpr k_timeout_t PAIRING_WINDOW = K_SECONDS(CONFIG_IB_BT_PAIRING_WINDOW_SEC);
    constexpr bt_security_t REQUIRED_SECURITY = BT_SECURITY_L4;

    // Pairing window: discoverable, with the name shown in the phone's device list.
    const struct bt_data PAIRING_ADV_DATA[] = {
        BT_DATA_BYTES(BT_DATA_FLAGS, (BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR)),
        BT_DATA_BYTES(BT_DATA_GAP_APPEARANCE, BT_BYTES_LIST_LE16(BT_APPEARANCE_GENERIC_INSULIN_PUMP)),
        BT_DATA_BYTES(BT_DATA_UUID16_ALL, BT_UUID_16_ENCODE(BT_UUID_IDS_VAL), BT_UUID_16_ENCODE(BT_UUID_CTS_VAL),
                      BT_UUID_16_ENCODE(BT_UUID_DIS_VAL)),
        BT_DATA(BT_DATA_NAME_COMPLETE, CONFIG_BT_DEVICE_NAME, sizeof(CONFIG_BT_DEVICE_NAME) - 1)};

    // Waiting for the bonded phone: not discoverable, and does not announce an insulin pump to bystanders.
    const struct bt_data KNOWN_PHONE_ADV_DATA[] = {BT_DATA_BYTES(BT_DATA_FLAGS, BT_LE_AD_NO_BREDR)};

    const struct bt_le_adv_param PAIRING_ADV_PARAM =
        BT_LE_ADV_PARAM_INIT(BT_LE_ADV_OPT_CONN, BT_GAP_ADV_FAST_INT_MIN_2, BT_GAP_ADV_FAST_INT_MAX_2, nullptr);
    const struct bt_le_adv_param KNOWN_PHONE_ADV_PARAM = BT_LE_ADV_PARAM_INIT(
        BT_LE_ADV_OPT_CONN | BT_LE_ADV_OPT_FILTER_CONN, BT_GAP_ADV_SLOW_INT_MIN, BT_GAP_ADV_SLOW_INT_MAX, nullptr);

    /**
     * @brief Addresses of all bonds. Every bond is a phone: no central-role device bonds yet.
     * @note When a sensor gets its own bond (CgmService), it must be excluded here.
     */
    struct BondList
    {
        std::array<bt_addr_le_t, CONFIG_BT_MAX_PAIRED> addrs{};
        size_t count = 0U;
    };

    BondList listBonds()
    {
        BondList list{};
        if (!bt_is_ready())
        {
            return list;
        }
        bt_foreach_bond(
            BT_ID_DEFAULT,
            [](const struct bt_bond_info *info, void *userData) {
                auto *bonds = static_cast<BondList *>(userData);
                if (info == nullptr || bonds == nullptr || bonds->count >= bonds->addrs.size())
                {
                    return;
                }
                bt_addr_le_copy(&bonds->addrs[bonds->count], &info->addr);
                ++bonds->count;
            },
            &list);
        return list;
    }
}

struct bt_conn_cb BLEComm::connCallbacks = {
    .connected = connected,
    .disconnected = disconnected,
    .recycled = recycled,
    .security_changed = securityChanged,
};

struct bt_conn_auth_cb BLEComm::connAuthCallbacks = {
    .pairing_accept = pairingAccept,
    .passkey_display = passkeyDisplay,
    .passkey_confirm = passkeyConfirm,
    .cancel = authCancel,
};

struct bt_conn_auth_info_cb BLEComm::connAuthInfoCallbacks = {
    .pairing_complete = pairingComplete,
    .pairing_failed = pairingFailed,
};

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

    if (!acceptClient(conn))
    {
        bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
        return;
    }

    // Without a request, the phone starts pairing or encryption itself. A link left unsecured is closed.
    const bool bonded = bt_le_bond_exists(BT_ID_DEFAULT, bt_conn_get_dst(conn));
    if (ble_pairing_policy::shouldRequestSecurity(atomic_get(&mPairingOpen) != 0, bonded))
    {
        const int secErr = bt_conn_set_security(conn, REQUIRED_SECURITY);
        if (secErr)
        {
            LOG_WRN("Security request failed (err %d)", secErr);
        }
    }

    if (mDispatcher)
    {
        const auto others = static_cast<uint8_t>(clientCount() - 1U);
        mDispatcher->dispatch<BtBluetoothStateChanged>({conn, BtState::BT_STATE_CONNECTED, others});
    }
    // The pairing window keeps advertising for a new phone while the current one is connected.
    k_work_submit(&advertisingWork);
}

bool BLEComm::acceptClient(struct bt_conn *conn)
{
    const bool bonded = bt_le_bond_exists(BT_ID_DEFAULT, bt_conn_get_dst(conn));
    const bool flightMode = atomic_get(&mFlightMode) != 0;
    if (!ble_pairing_policy::mayConnect(atomic_get(&mPairingOpen) != 0, bonded, flightMode))
    {
        LOG_WRN("Connection refused: %s", flightMode ? "flight mode active" : "pairing window is closed");
        return false;
    }

    bool stored = false;
    {
        utils::lock_guard<utils::mutex> lock(mConnectionsMutex);
        for (auto &client : mClientConnections)
        {
            if (client == nullptr)
            {
                client = bt_conn_ref(conn);
                stored = true;
                break;
            }
        }
    }

    if (!stored)
    {
        LOG_ERR("No free client connection, disconnecting");
        return false;
    }
    setSecureDeadline(conn, UNSECURED_LINK_TIMEOUT);
    return true;
}

bool BLEComm::removeClient(struct bt_conn *conn)
{
    struct bt_conn *removed = nullptr;
    {
        utils::lock_guard<utils::mutex> lock(mConnectionsMutex);
        for (size_t i = 0U; i < mClientConnections.size(); ++i)
        {
            if (mClientConnections[i] == conn)
            {
                removed = mClientConnections[i];
                mClientConnections[i] = nullptr;
                mSecureDeadlinesMs[i] = 0;
                break;
            }
        }
    }

    if (removed == nullptr)
    {
        return false;
    }
    bt_conn_unref(removed);
    return true;
}

void BLEComm::disconnected(struct bt_conn *conn, uint8_t reason)
{
    char addr[BT_ADDR_LE_STR_LEN];
    bt_addr_le_to_str(bt_conn_get_dst(conn), addr, sizeof(addr));
    LOG_INF("Disconnected (reason 0x%02x), dst: %s", reason, addr);

    if (!removeClient(conn))
    {
        // A refused device was never announced as connected.
        if (atomic_get(&mFlightMode) == 0)
        {
            k_work_submit(&advertisingWork);
        }
        return;
    }

    const size_t remaining = clientCount();
    if (atomic_get(&mFlightMode) != 0)
    {
        if (remaining == 0U)
        {
            (void)k_work_reschedule(&btDisableWork, K_NO_WAIT);
        }
    }
    else
    {
        k_work_submit(&advertisingWork);
    }
    if (mDispatcher)
    {
        const auto others = static_cast<uint8_t>(remaining);
        mDispatcher->dispatch<BtBluetoothStateChanged>({conn, BtState::BT_STATE_DISCONNECTED, others});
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
        // Never delete the bond here: anyone using the phone's address could otherwise unpair the real phone.
        LOG_ERR("Security failed: level %u, err %d", level, err);
        setSecureDeadline(conn, FAILED_LINK_GRACE);
    }
}

void BLEComm::recycled(void)
{
    // Only retry a failed start: stopping connectable advertising also frees a connection object, so
    // restarting unconditionally from here would loop forever.
    if (atomic_cas(&mAdvertisingRetry, 1, 0))
    {
        k_work_submit(&advertisingWork);
    }
}

void BLEComm::btReady(int err)
{
    atomic_set(&mBtReadyErr, err);
    if (err != 0)
    {
        LOG_ERR("Bluetooth failed to initialise: %d", err);
    }

    if (atomic_cas(&mAsyncEnabling, 1, 0))
    {
        k_work_submit(&btEnabledWork);
        return;
    }
    k_sem_give(&semBtReady);
}

void BLEComm::initWork()
{
    k_work_init(&advertisingWork, advertisingWorkHandler);
    k_work_init(&replacePhoneWork, replacePhoneWorkHandler);
    k_work_init(&forgetPhoneWork, forgetPhoneWorkHandler);
    k_work_init(&flightModeWork, flightModeWorkHandler);
    k_work_init(&btEnabledWork, btEnabledWorkHandler);
    k_work_init_delayable(&btDisableWork, btDisableWorkHandler);
    k_work_init_delayable(&pairingWindowWork, pairingWindowWorkHandler);
    k_work_init_delayable(&linkCheckWork, linkCheckWorkHandler);
}

void BLEComm::subscribeEvents()
{
    if (mDispatcher == nullptr)
    {
        LOG_ERR("No event dispatcher: pairing is unavailable");
        return;
    }
    bool ok = mDispatcher->subscribe<BtPassKeyConfirmResponse>(BLEComm::onBtPassKeyConfirmResponse);
    ok = mDispatcher->subscribe<BtPairingModeRequest>(BLEComm::onBtPairingModeRequest) && ok;
    ok = mDispatcher->subscribe<BtForgetPhoneRequest>(BLEComm::onBtForgetPhoneRequest) && ok;
    ok = mDispatcher->subscribe<BtFlightModeRequest>(BLEComm::onBtFlightModeRequest) && ok;
    ok = mDispatcher->subscribe<BtFlightModeStatusRequest>(BLEComm::onBtFlightModeStatusRequest) && ok;
    if (!ok)
    {
        LOG_ERR("BLEComm failed to subscribe to all events");
    }
}

void BLEComm::loadFlightModeSetting()
{
    if (!IS_ENABLED(CONFIG_SETTINGS))
    {
        return;
    }
    const int initErr = settings_subsys_init();
    if (initErr != 0)
    {
        LOG_ERR("Failed to init settings subsystem (%d): failing closed to flight mode", initErr);
        atomic_set(&mFlightMode, 1);
        atomic_set(&mRequestedFlightMode, 1);
        return;
    }
    uint8_t stored = 0U;
    const ssize_t len = settings_load_one(ble_pairing_policy::FLIGHT_MODE_SETTING_KEY, &stored, sizeof(stored));
    const bool enabled = ble_pairing_policy::decodeFlightModeSetting(len, stored);
    atomic_set(&mFlightMode, enabled ? 1 : 0);
    atomic_set(&mRequestedFlightMode, enabled ? 1 : 0);
    if (enabled)
    {
        LOG_INF("Flight mode restored from storage (len=%zd, val=%u)", len, static_cast<unsigned>(stored));
    }
}

void BLEComm::finishBluetoothEnable()
{
    if (IS_ENABLED(CONFIG_SETTINGS))
    {
        if (!mSettingsLoadedOnce)
        {
            settings_load();
            mSettingsLoadedOnce = true;
        }
        else
        {
            settings_load_subtree("bt");
        }
    }
    if (device_identity::publish() != 0)
    {
        LOG_ERR("The phone cannot read this pump's serial number");
    }
    LOG_DBG("Bluetooth initialized");
}

bool BLEComm::enableBluetoothSync()
{
    if (bt_is_ready())
    {
        return true;
    }
    k_sem_reset(&semBtReady);
    atomic_set(&mBtReadyErr, 0);

    const int err = bt_enable(btReady);
    if (err != 0)
    {
        LOG_ERR("Bluetooth enable failed: %d", err);
        return false;
    }

    k_sem_take(&semBtReady, K_FOREVER);
    if (atomic_get(&mBtReadyErr) != 0)
    {
        return false;
    }

    finishBluetoothEnable();
    return true;
}

static int persistFlightMode(bool enable)
{
    if (!IS_ENABLED(CONFIG_SETTINGS))
    {
        return 0;
    }
    const uint8_t value = enable ? 1U : 0U;
    return settings_save_one(ble_pairing_policy::FLIGHT_MODE_SETTING_KEY, &value, sizeof(value));
}

void BLEComm::disableBluetooth()
{
    const bool fromPhone = atomic_set(&mFlightModeFromPhone, 0) != 0;
    if (!bt_is_ready())
    {
        publishFlightModeState(true, fromPhone);
        return;
    }
    if (IS_ENABLED(CONFIG_BT_USERCHAN))
    {
        // Zephyr's POSIX userchan driver does not abort its rx_thread in uc_close(), so a subsequent
        // bt_enable() overwrites the running thread control block and stalls. Keep the transport open on
        // native_sim while policy, adv stop, and disconnect keep the simulated radio silent.
        if (clientCount() == 0U)
        {
            LOG_INF("Flight mode active: Bluetooth disabled");
            publishFlightModeState(true, fromPhone);
            return;
        }
        LOG_ERR("Client still connected on native_sim; reverting flight mode");
    }
    else
    {
        const int err = bt_disable();
        if (err == 0 || err == -EALREADY)
        {
            LOG_INF("Flight mode active: Bluetooth disabled");
            publishFlightModeState(true, fromPhone);
            return;
        }
        LOG_ERR("bt_disable failed (%d); reverting flight mode", err);
    }

    atomic_set(&mFlightMode, 0);
    atomic_set(&mRequestedFlightMode, 0);
    (void)persistFlightMode(false);
    publishFlightModeState(false, false);
    k_work_submit(&advertisingWork);
}

void BLEComm::init(EventDispatcher *dispatcher)
{
    mDispatcher = dispatcher;

    initWork();
    subscribeEvents();

    LOG_INF("Bluetooth initialising");
    int err = bt_conn_auth_cb_register(&connAuthCallbacks);
    if (err)
    {
        LOG_ERR("Failed to register auth callback: %d", err);
    }

    err = bt_conn_auth_info_cb_register(&connAuthInfoCallbacks);
    if (err)
    {
        LOG_ERR("Failed to register auth info callback: %d", err);
    }

    bt_conn_cb_register(&connCallbacks);

    loadFlightModeSetting();
    if (atomic_get(&mFlightMode) != 0)
    {
        LOG_INF("Flight mode active at boot: skipping bt_enable");
        publishFlightModeState(true, false);
        return;
    }

    if (!enableBluetoothSync())
    {
        return;
    }

    publishFlightModeState(false, false);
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

enum bt_security_err BLEComm::pairingAccept(struct bt_conn *conn, const struct bt_conn_pairing_feat *feat)
{
    ARG_UNUSED(feat);
    struct bt_conn_info info{};
    if (bt_conn_get_info(conn, &info) != 0)
    {
        LOG_ERR("Pairing refused: no connection info");
        return BT_SECURITY_ERR_PAIR_NOT_ALLOWED;
    }
    const bool isPeripheral = (info.role == BT_CONN_ROLE_PERIPHERAL);
    const bool flightMode = atomic_get(&mFlightMode) != 0;
    if (!ble_pairing_policy::mayPair(atomic_get(&mPairingOpen) != 0, isPeripheral, flightMode))
    {
        LOG_WRN("Pairing refused: %s", flightMode ? "flight mode active" : "pairing window is closed");
        return BT_SECURITY_ERR_PAIR_NOT_ALLOWED;
    }
    return BT_SECURITY_ERR_SUCCESS;
}

void BLEComm::pairingComplete(struct bt_conn *conn, bool bonded)
{
    LOG_INF("Pairing complete, bonded: %d", bonded);
    if (!isClient(conn))
    {
        return;
    }
    if (!bonded)
    {
        LOG_ERR("Phone paired without bonding, dropping it");
        bt_conn_disconnect(conn, BT_HCI_ERR_AUTH_FAIL);
        publishPairingState(BtPairingState::FAILED, conn);
        return;
    }

    // One phone at a time: close the window and drop every older phone.
    atomic_set(&mPairingOpen, 0);
    (void)k_work_cancel_delayable(&pairingWindowWork);
    {
        utils::lock_guard<utils::mutex> lock(mConnectionsMutex);
        bt_addr_le_copy(&mPairedPhone, bt_conn_get_dst(conn));
    }
    k_work_submit(&replacePhoneWork);
    publishPairingState(BtPairingState::SUCCEEDED, conn);
}

void BLEComm::pairingFailed(struct bt_conn *conn, enum bt_security_err reason)
{
    LOG_ERR("Pairing failed: %d", reason);
    if (!isClient(conn))
    {
        return;
    }
    setSecureDeadline(conn, FAILED_LINK_GRACE);
    publishPairingState(BtPairingState::FAILED, conn);
}

void BLEComm::publishPairingState(BtPairingState state, struct bt_conn *conn)
{
    if (mDispatcher == nullptr)
    {
        return;
    }
    uint16_t remainingSec = 0U;
    if (atomic_get(&mPairingOpen) != 0)
    {
        const k_ticks_t ticks = k_work_delayable_remaining_get(&pairingWindowWork);
        remainingSec = static_cast<uint16_t>(DIV_ROUND_UP(k_ticks_to_ms_ceil64(ticks), MSEC_PER_SEC));
    }
    mDispatcher->dispatch<BtPairingStateChanged>({state, conn, remainingSec, listBonds().count > 0U});
}

void BLEComm::onBtPairingModeRequest(const BtPairingModeRequest &request)
{
    if (request.enable)
    {
        if (atomic_get(&mFlightMode) != 0)
        {
            LOG_WRN("Pairing window refused: flight mode is active");
            publishPairingState(BtPairingState::CLOSED, nullptr);
            return;
        }
        LOG_INF("Pairing window open for %d s", CONFIG_IB_BT_PAIRING_WINDOW_SEC);
        (void)k_work_reschedule(&pairingWindowWork, PAIRING_WINDOW);
        atomic_set(&mPairingOpen, 1);
        k_work_submit(&advertisingWork);
        publishPairingState(BtPairingState::OPEN, nullptr);
        return;
    }
    if (atomic_get(&mPairingOpen) != 0)
    {
        (void)k_work_reschedule(&pairingWindowWork, K_NO_WAIT);
    }
}

void BLEComm::onBtForgetPhoneRequest(const BtForgetPhoneRequest &request)
{
    ARG_UNUSED(request);
    k_work_submit(&forgetPhoneWork);
}

void BLEComm::onBtFlightModeRequest(const BtFlightModeRequest &request)
{
    atomic_set(&mRequestedFlightMode, request.enable ? 1 : 0);
    atomic_set(&mFlightModeFromPhone, (request.enable && request.fromPhone) ? 1 : 0);
    k_work_submit(&flightModeWork);
}

void BLEComm::onBtFlightModeStatusRequest(const BtFlightModeStatusRequest &request)
{
    ARG_UNUSED(request);
    publishFlightModeState(atomic_get(&mFlightMode) != 0, false);
}

void BLEComm::publishFlightModeState(bool enabled, bool fromPhone)
{
    if (mDispatcher != nullptr)
    {
        mDispatcher->dispatch<BtFlightModeStateChanged>({enabled, fromPhone});
    }
}

void BLEComm::disconnectAllClients()
{
    std::array<struct bt_conn *, CONFIG_IB_BT_MAX_CLIENT_CONNECTIONS> active{};
    {
        utils::lock_guard<utils::mutex> lock(mConnectionsMutex);
        for (size_t i = 0U; i < mClientConnections.size(); ++i)
        {
            if (mClientConnections[i] != nullptr)
            {
                active[i] = bt_conn_ref(mClientConnections[i]);
            }
        }
    }
    for (auto *conn : active)
    {
        if (conn == nullptr)
        {
            continue;
        }
        const int err = bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
        if (err && err != -ENOTCONN)
        {
            LOG_ERR("Failed to disconnect client for flight mode: %d", err);
        }
        bt_conn_unref(conn);
    }
}

void BLEComm::btEnabledWorkHandler(struct k_work *work)
{
    ARG_UNUSED(work);
    if (atomic_get(&mBtReadyErr) != 0)
    {
        LOG_ERR("Async Bluetooth enable failed (%d); staying in flight mode",
                static_cast<int>(atomic_get(&mBtReadyErr)));
        atomic_set(&mFlightMode, 1);
        atomic_set(&mRequestedFlightMode, 1);
        publishFlightModeState(true, false);
        return;
    }

    finishBluetoothEnable();

    // If flight mode was re-requested while bt_enable() was in flight, shut back down cleanly.
    if (atomic_get(&mRequestedFlightMode) != 0)
    {
        disableBluetooth();
        return;
    }

    if (persistFlightMode(false) != 0)
    {
        LOG_ERR("Failed to clear persisted flight mode");
    }
    atomic_set(&mFlightMode, 0);
    publishFlightModeState(false, false);
    LOG_INF("Flight mode disabled: BLE ready");
    k_work_submit(&advertisingWork);
}

void BLEComm::btDisableWorkHandler(struct k_work *work)
{
    ARG_UNUSED(work);
    if (atomic_get(&mFlightMode) != 0)
    {
        disableBluetooth();
    }
}

void BLEComm::flightModeWorkHandler(struct k_work *work)
{
    ARG_UNUSED(work);
    const bool enable = atomic_get(&mRequestedFlightMode) != 0;
    const bool wasEnabled = atomic_get(&mFlightMode) != 0;

    if (enable)
    {
        const int saveErr = persistFlightMode(true);
        if (saveErr != 0)
        {
            LOG_ERR("Failed to persist flight mode (%d); refusing transition", saveErr);
            atomic_set(&mFlightModeFromPhone, 0);
            atomic_set(&mRequestedFlightMode, wasEnabled ? 1 : 0);
            publishFlightModeState(wasEnabled, false);
            return;
        }

        atomic_set(&mFlightMode, 1);
        LOG_INF("Flight mode requested (%s): turning BLE radio off",
                (atomic_get(&mFlightModeFromPhone) != 0) ? "phone" : "pump");
        if (atomic_cas(&mPairingOpen, 1, 0))
        {
            (void)k_work_cancel_delayable(&pairingWindowWork);
            publishPairingState(BtPairingState::CLOSED, nullptr);
        }
        if (bt_is_ready())
        {
            (void)bt_le_adv_stop();
            if (clientCount() > 0U)
            {
                disconnectAllClients();
                (void)k_work_reschedule(&btDisableWork, FLIGHT_MODE_DISABLE_GRACE);
            }
            else
            {
                disableBluetooth();
            }
        }
        else if (atomic_get(&mAsyncEnabling) == 0)
        {
            publishFlightModeState(true, atomic_set(&mFlightModeFromPhone, 0) != 0);
        }
        return;
    }

    (void)k_work_cancel_delayable(&btDisableWork);
    if (wasEnabled)
    {
        LOG_INF("Flight mode disabled: resuming BLE");
    }
    if (!bt_is_ready())
    {
        if (!atomic_cas(&mAsyncEnabling, 0, 1))
        {
            return;
        }
        atomic_set(&mBtReadyErr, 0);
        const int err = bt_enable(btReady);
        if (err != 0)
        {
            atomic_set(&mAsyncEnabling, 0);
            LOG_ERR("Failed to start Bluetooth re-enable (%d); staying in flight mode", err);
            atomic_set(&mFlightMode, 1);
            atomic_set(&mRequestedFlightMode, 1);
            publishFlightModeState(true, false);
        }
        return;
    }

    if (persistFlightMode(false) != 0)
    {
        LOG_ERR("Failed to clear persisted flight mode");
    }
    atomic_set(&mFlightMode, 0);
    publishFlightModeState(false, false);
    LOG_INF("Flight mode disabled: BLE ready");
    k_work_submit(&advertisingWork);
}

void BLEComm::pairingWindowWorkHandler(struct k_work *work)
{
    ARG_UNUSED(work);
    if (!atomic_cas(&mPairingOpen, 1, 0))
    {
        return; // A phone paired just before the timeout.
    }
    LOG_INF("Pairing window closed");
    expireUnsecuredClients();
    k_work_submit(&advertisingWork);
    publishPairingState(BtPairingState::CLOSED, nullptr);
}

void BLEComm::replacePhoneWorkHandler(struct k_work *work)
{
    ARG_UNUSED(work);
    bt_addr_le_t keep{};
    {
        utils::lock_guard<utils::mutex> lock(mConnectionsMutex);
        bt_addr_le_copy(&keep, &mPairedPhone);
    }

    const BondList bonds = listBonds();
    for (size_t i = 0U; i < bonds.count; ++i)
    {
        if (bt_addr_le_eq(&bonds.addrs[i], &keep))
        {
            continue;
        }
        const int err = bt_unpair(BT_ID_DEFAULT, &bonds.addrs[i]);
        if (err)
        {
            LOG_ERR("Failed to remove the previous phone: %d", err);
        }
    }
    k_work_submit(&advertisingWork);
}

void BLEComm::forgetPhoneWorkHandler(struct k_work *work)
{
    ARG_UNUSED(work);
    if (!bt_is_ready())
    {
        LOG_WRN("Cannot forget phone while Bluetooth is disabled");
        return;
    }
    const BondList bonds = listBonds();
    LOG_INF("Forgetting %u bonded phone(s)", static_cast<unsigned>(bonds.count));
    for (size_t i = 0U; i < bonds.count; ++i)
    {
        const int err = bt_unpair(BT_ID_DEFAULT, &bonds.addrs[i]);
        if (err)
        {
            LOG_ERR("Failed to forget phone: %d", err);
        }
    }
    k_work_submit(&advertisingWork);
}

void BLEComm::linkCheckWorkHandler(struct k_work *work)
{
    ARG_UNUSED(work);
    const int64_t nowMs = k_uptime_get();
    int64_t nextMs = INT64_MAX;
    std::array<struct bt_conn *, CONFIG_IB_BT_MAX_CLIENT_CONNECTIONS> expired{};

    {
        utils::lock_guard<utils::mutex> lock(mConnectionsMutex);
        for (size_t i = 0U; i < mClientConnections.size(); ++i)
        {
            struct bt_conn *conn = mClientConnections[i];
            if (conn == nullptr || bt_conn_get_security(conn) >= REQUIRED_SECURITY)
            {
                continue;
            }
            if (mSecureDeadlinesMs[i] <= nowMs)
            {
                expired[i] = bt_conn_ref(conn);
                continue;
            }
            nextMs = MIN(nextMs, mSecureDeadlinesMs[i]);
        }
    }

    // Disconnect without the lock: the Bluetooth thread may need it to finish the HCI command.
    for (auto *conn : expired)
    {
        if (conn == nullptr)
        {
            continue;
        }
        LOG_WRN("Closing link that was not secured in time");
        const int err = bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
        if (err && err != -ENOTCONN)
        {
            LOG_ERR("Failed to close unsecured link: %d", err);
        }
        bt_conn_unref(conn);
    }

    if (nextMs != INT64_MAX)
    {
        (void)k_work_schedule(&linkCheckWork, K_MSEC(nextMs - nowMs));
    }
}

void BLEComm::setSecureDeadline(struct bt_conn *conn, k_timeout_t timeout)
{
    const int64_t deadlineMs = k_uptime_get() + k_ticks_to_ms_ceil64(timeout.ticks);
    utils::lock_guard<utils::mutex> lock(mConnectionsMutex);
    for (size_t i = 0U; i < mClientConnections.size(); ++i)
    {
        if (mClientConnections[i] == conn)
        {
            mSecureDeadlinesMs[i] = deadlineMs;
            // An earlier check reschedules itself for the remaining links.
            (void)k_work_reschedule(&linkCheckWork, K_NO_WAIT);
            break;
        }
    }
}

void BLEComm::expireUnsecuredClients()
{
    {
        utils::lock_guard<utils::mutex> lock(mConnectionsMutex);
        mSecureDeadlinesMs.fill(0);
    }
    (void)k_work_reschedule(&linkCheckWork, K_NO_WAIT);
}

bool BLEComm::isClient(struct bt_conn *conn)
{
    utils::lock_guard<utils::mutex> lock(mConnectionsMutex);
    for (const auto *client : mClientConnections)
    {
        if (conn != nullptr && client == conn)
        {
            return true;
        }
    }
    return false;
}

size_t BLEComm::clientCount()
{
    size_t count = 0U;
    utils::lock_guard<utils::mutex> lock(mConnectionsMutex);
    for (const auto *client : mClientConnections)
    {
        count += (client != nullptr) ? 1U : 0U;
    }
    return count;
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

int BLEComm::fillAcceptList()
{
    int err = bt_le_filter_accept_list_clear();
    if (err)
    {
        LOG_ERR("Failed to clear the accept list: %d", err);
        return err;
    }
    const BondList bonds = listBonds();
    for (size_t i = 0U; i < bonds.count; ++i)
    {
        err = bt_le_filter_accept_list_add(&bonds.addrs[i]);
        if (err)
        {
            LOG_ERR("Failed to add the phone to the accept list: %d", err);
            return err;
        }
    }
    return 0;
}

void BLEComm::advertisingWorkHandler(struct k_work *work)
{
    ARG_UNUSED(work);
    if (!bt_is_ready())
    {
        return;
    }
    // Always restart: the accept list can only change while advertising is stopped.
    int err = bt_le_adv_stop();
    if (err)
    {
        LOG_WRN("Advertising failed to stop (ret %d)", err);
    }

    const auto mode =
        ble_pairing_policy::advertisingMode(atomic_get(&mPairingOpen) != 0, listBonds().count > 0U, clientCount(),
                                            mClientConnections.size(), atomic_get(&mFlightMode) != 0);
    switch (mode)
    {
    case ble_pairing_policy::AdvertisingMode::PAIRING:
        err = bt_le_adv_start(&PAIRING_ADV_PARAM, PAIRING_ADV_DATA, ARRAY_SIZE(PAIRING_ADV_DATA), nullptr, 0);
        break;
    case ble_pairing_policy::AdvertisingMode::KNOWN_PHONE:
        err = fillAcceptList();
        if (!err)
        {
            err = bt_le_adv_start(&KNOWN_PHONE_ADV_PARAM, KNOWN_PHONE_ADV_DATA, ARRAY_SIZE(KNOWN_PHONE_ADV_DATA),
                                  nullptr, 0);
        }
        break;
    case ble_pairing_policy::AdvertisingMode::OFF:
    default:
        LOG_INF("Advertising off");
        return;
    }

    if (err)
    {
        // Retried from recycled() when no connection object was free.
        LOG_WRN("Advertising failed to start (ret %d)", err);
        atomic_set(&mAdvertisingRetry, 1);
        return;
    }
    LOG_INF("Advertising: %s", (mode == ble_pairing_policy::AdvertisingMode::PAIRING) ? "pairing" : "known phone");
}
