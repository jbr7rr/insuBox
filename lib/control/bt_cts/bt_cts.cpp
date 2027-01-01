#include "bt_cts.h"
#include "CurrentTimeCodec.h"
#include "CurrentTimeWriter.h"

#include <utils/IClock.h>
#include <utils/mutex.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>

#define LOG_LEVEL LOG_LEVEL_DBG
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_bt_cts);

namespace bt_cts
{
    namespace
    {
        // CTS 1.1 §1.6: Common Profile and Service Error Code "Data field ignored" (0x80).
        constexpr uint8_t ATT_ERR_DATA_FIELD_IGNORED = 0x80U;
    } // namespace

    static EventDispatcher *sDispatcher = nullptr;

    static utils::mutex sMutex; // Guards the time zone, which PumpService and the phone use at the same time
    static TimeZoneSetting sTimeZone{};
    static atomic_t sPendingAdjustReason = ATOMIC_INIT(0);

    static TimeZoneSetting currentTimeZone()
    {
        utils::lock_guard lock(sMutex);
        return sTimeZone;
    }

    void update(const TimeZoneSetting &timeZone)
    {
        utils::lock_guard lock(sMutex);
        sTimeZone = timeZone;
    }

    void init(EventDispatcher &dispatcher)
    {
        sDispatcher = &dispatcher;
        LOG_DBG("Initializing CTS service");
    }

    static ssize_t readCurrentTime(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf, uint16_t len,
                                   uint16_t offset)
    {
        const auto value = encodeCurrentTime(SystemClock{}.now(), currentTimeZone());
        if (!value.has_value())
        {
            LOG_ERR("Clock value cannot be converted");
            return BT_GATT_ERR(BT_ATT_ERR_UNLIKELY);
        }
        return bt_gatt_attr_read(conn, attr, buf, len, offset, value->data(), value->size());
    }

    static ssize_t toAttResult(SetTimeResult result, uint16_t len)
    {
        switch (result)
        {
        case SetTimeResult::OK:
            return len;
        case SetTimeResult::WRONG_LENGTH:
            LOG_ERR("Time value has a wrong length: %u", len);
            return BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN);
        case SetTimeResult::INVALID_VALUE:
            LOG_ERR("Time value is out of range");
            return BT_GATT_ERR(ATT_ERR_DATA_FIELD_IGNORED);
        case SetTimeResult::CLOCK_FAILED:
        default:
            LOG_ERR("The clock was not set");
            return BT_GATT_ERR(BT_ATT_ERR_UNLIKELY);
        }
    }

    static ssize_t checkWrite(uint16_t offset)
    {
        if (offset != 0U)
        {
            return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
        }
        if (sDispatcher == nullptr)
        {
            LOG_ERR("Current Time Service is not ready");
            return BT_GATT_ERR(BT_ATT_ERR_UNLIKELY);
        }
        return 0;
    }

    static ssize_t onCurrentTimeWrite(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf,
                                      uint16_t len, uint16_t offset, uint8_t flags)
    {
        const ssize_t error = checkWrite(offset);
        if (error != 0)
        {
            return error;
        }
        const SystemClock clock{};
        const TimeZoneSetting timeZone = currentTimeZone();
        return toAttResult(writeCurrentTime(static_cast<const uint8_t *>(buf), len, *sDispatcher, clock, timeZone),
                           len);
    }

    static ssize_t onLocalTimeWrite(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf,
                                    uint16_t len, uint16_t offset, uint8_t flags)
    {
        const ssize_t error = checkWrite(offset);
        if (error != 0)
        {
            return error;
        }
        return toAttResult(writeLocalTime(static_cast<const uint8_t *>(buf), len, *sDispatcher), len);
    }

    static ssize_t readLocalTimeInfo(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf, uint16_t len,
                                     uint16_t offset)
    {
        const LocalTimeValue value = encodeLocalTime(currentTimeZone(), SystemClock{}.now());
        return bt_gatt_attr_read(conn, attr, buf, len, offset, value.data(), value.size());
    }

    BT_GATT_SERVICE_DEFINE(bt_cts, BT_GATT_PRIMARY_SERVICE(BT_UUID_CTS),
                           BT_GATT_CHARACTERISTIC(BT_UUID_CTS_CURRENT_TIME,
                                                  BT_GATT_CHRC_READ | BT_GATT_CHRC_WRITE | BT_GATT_CHRC_NOTIFY,
                                                  BT_GATT_PERM_READ_AUTHEN | BT_GATT_PERM_WRITE_AUTHEN, readCurrentTime,
                                                  onCurrentTimeWrite, NULL),
                           BT_GATT_CCC(NULL, BT_GATT_PERM_READ_AUTHEN | BT_GATT_PERM_WRITE_AUTHEN),
                           BT_GATT_CHARACTERISTIC(BT_UUID_CTS_LOCAL_TIME_INFO, BT_GATT_CHRC_READ | BT_GATT_CHRC_WRITE,
                                                  BT_GATT_PERM_READ_AUTHEN | BT_GATT_PERM_WRITE_AUTHEN,
                                                  readLocalTimeInfo, onLocalTimeWrite, NULL));

    static void notifyWorkHandler(struct k_work *work)
    {
        ARG_UNUSED(work);
        const auto reason = static_cast<uint8_t>(atomic_set(&sPendingAdjustReason, 0));
        if (reason == 0U)
        {
            return;
        }
        const auto value = encodeCurrentTime(SystemClock{}.now(), currentTimeZone(), reason);
        if (!value.has_value())
        {
            LOG_ERR("Clock value cannot be converted for notification");
            return;
        }
        const int err = bt_gatt_notify(NULL, &bt_cts.attrs[1], value->data(), value->size());
        if (err != 0 && err != -ENOTCONN && err != -EPERM)
        {
            LOG_WRN("Current Time not sent (err %d)", err);
        }
    }

    K_WORK_DEFINE(sNotifyWork, notifyWorkHandler);

    void notifyCurrentTime(uint8_t adjustReason)
    {
        if (adjustReason == 0U)
        {
            return;
        }
        (void)atomic_or(&sPendingAdjustReason, static_cast<atomic_val_t>(adjustReason));
        (void)k_work_submit(&sNotifyWork);
    }

} // namespace bt_cts
