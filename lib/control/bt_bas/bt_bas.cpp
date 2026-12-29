#include "bt_bas.h"

#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>

#define LOG_LEVEL LOG_LEVEL_INF
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_bt_bas);

namespace
{
    constexpr atomic_val_t LEVEL_UNKNOWN = -1;
    constexpr uint8_t MAX_LEVEL_PERCENT = 100U;

    atomic_t sLevel = ATOMIC_INIT(LEVEL_UNKNOWN);
    atomic_t sNotifiedLevel = ATOMIC_INIT(LEVEL_UNKNOWN);

    ssize_t readLevel(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf, uint16_t len, uint16_t offset)
    {
        const atomic_val_t current = atomic_get(&sLevel);
        if (current == LEVEL_UNKNOWN)
        {
            return BT_GATT_ERR(BT_ATT_ERR_UNLIKELY);
        }
        const auto level = static_cast<uint8_t>(current);
        return bt_gatt_attr_read(conn, attr, buf, len, offset, &level, sizeof(level));
    }

    BT_GATT_SERVICE_DEFINE(sBatteryService, BT_GATT_PRIMARY_SERVICE(BT_UUID_BAS),
                           BT_GATT_CHARACTERISTIC(BT_UUID_BAS_BATTERY_LEVEL, BT_GATT_CHRC_READ | BT_GATT_CHRC_NOTIFY,
                                                  BT_GATT_PERM_READ_AUTHEN, readLevel, NULL, NULL),
                           BT_GATT_CCC(NULL, BT_GATT_PERM_READ_AUTHEN | BT_GATT_PERM_WRITE_AUTHEN));

    void notifyWorkHandler(struct k_work *work)
    {
        ARG_UNUSED(work);
        const atomic_val_t current = atomic_get(&sLevel);
        if (current == LEVEL_UNKNOWN || current == atomic_get(&sNotifiedLevel))
        {
            return;
        }
        const auto level = static_cast<uint8_t>(current);
        const int err = bt_gatt_notify(NULL, &sBatteryService.attrs[1], &level, sizeof(level));
        if (err == 0)
        {
            atomic_set(&sNotifiedLevel, current);
        }
        else if (err != -ENOTCONN && err != -EPERM)
        {
            LOG_WRN("Battery level not sent (err %d)", err);
        }
    }

    K_WORK_DEFINE(sNotifyWork, notifyWorkHandler);

    // BAS 3.1.1: a change while the phone was away is notified once it is back. The last notification before a link
    // loss may not have arrived either, so always send the current level.
    void securityChanged(struct bt_conn *conn, bt_security_t level, enum bt_security_err err)
    {
        ARG_UNUSED(conn);
        if (err == BT_SECURITY_ERR_SUCCESS && level >= BT_SECURITY_L3)
        {
            atomic_set(&sNotifiedLevel, LEVEL_UNKNOWN);
            (void)k_work_submit(&sNotifyWork);
        }
    }

    BT_CONN_CB_DEFINE(sConnCallbacks) = {
        .security_changed = securityChanged,
    };
} // namespace

void bt_bas::update(const BatteryStatus &status)
{
    if (status.batteryValid && status.socPercent > MAX_LEVEL_PERCENT)
    {
        LOG_ERR("Invalid battery level: %u %%", status.socPercent);
        return;
    }
    const atomic_val_t next = status.batteryValid ? static_cast<atomic_val_t>(status.socPercent) : LEVEL_UNKNOWN;
    const atomic_val_t prev = atomic_set(&sLevel, next);
    if (next != LEVEL_UNKNOWN && next != prev)
    {
        (void)k_work_submit(&sNotifyWork);
    }
}
