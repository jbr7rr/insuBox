#include "bt_cts.h"
#include "CurrentTimeCodec.h"
#include "CurrentTimeWriter.h"

#include <utils/IClock.h>
#include <utils/mutex.h>

#define LOG_LEVEL LOG_LEVEL_DBG
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_bt_cts);

namespace bt_cts
{
    static EventDispatcher *sDispatcher = nullptr;

    static utils::mutex sMutex; // Guards the time zone, which PumpService and the phone use at the same time
    static TimeZoneSetting sTimeZone{};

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
        const auto value = encodeCurrentTime(SystemClock{}.now());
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
            return BT_GATT_ERR(BT_ATT_ERR_OUT_OF_RANGE);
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
        return toAttResult(writeCurrentTime(static_cast<const uint8_t *>(buf), len, *sDispatcher, clock), len);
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
        TimeZoneSetting timeZone{};
        {
            utils::lock_guard lock(sMutex);
            timeZone = sTimeZone;
        }
        const LocalTimeValue value = encodeLocalTime(timeZone, SystemClock{}.now());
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

} // namespace bt_cts
