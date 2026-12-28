#include "bt_cts.h"
#include "CurrentTimeCodec.h"
#include "CurrentTimeWriter.h"

#include <cerrno>

#define LOG_LEVEL LOG_LEVEL_DBG
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_bt_cts);

namespace bt_cts
{
    static EventDispatcher *sDispatcher = nullptr;

    static int setSystemClock(time_t time)
    {
        const struct timespec newTime = {.tv_sec = time, .tv_nsec = 0};
        return clock_settime(CLOCK_REALTIME, &newTime);
    }

    void init(EventDispatcher &dispatcher)
    {
        sDispatcher = &dispatcher;
        LOG_DBG("Initializing CTS service");
    }

    static ssize_t readCurrentTime(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf, uint16_t len,
                                   uint16_t offset)
    {
        struct timespec now{};
        if (clock_gettime(CLOCK_REALTIME, &now) != 0)
        {
            LOG_ERR("Failed to read the clock: %d", errno);
            return BT_GATT_ERR(BT_ATT_ERR_UNLIKELY);
        }
        const auto value = encodeCurrentTime(now.tv_sec);
        if (!value.has_value())
        {
            LOG_ERR("Clock value cannot be converted");
            return BT_GATT_ERR(BT_ATT_ERR_UNLIKELY);
        }
        return bt_gatt_attr_read(conn, attr, buf, len, offset, value->data(), value->size());
    }

    static ssize_t onCurrentTimeWrite(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf,
                                      uint16_t len, uint16_t offset, uint8_t flags)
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

        switch (writeCurrentTime(static_cast<const uint8_t *>(buf), len, *sDispatcher, setSystemClock))
        {
        case SetTimeResult::OK:
            return len;
        case SetTimeResult::WRONG_LENGTH:
            LOG_ERR("Current Time has a wrong length: %u", len);
            return BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN);
        case SetTimeResult::INVALID_TIME:
            LOG_ERR("Current Time is not a valid date and time");
            return BT_GATT_ERR(BT_ATT_ERR_OUT_OF_RANGE);
        case SetTimeResult::CLOCK_FAILED:
        default:
            LOG_ERR("Failed to set the clock: %d", errno);
            return BT_GATT_ERR(BT_ATT_ERR_UNLIKELY);
        }
    }

    static ssize_t readLocalTimeInfo(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf, uint16_t len,
                                     uint16_t offset)
    {
        // Always UTC for now
        // TODO: Arrange local time info
        // GATT layout: see
        // https://btprodspecificationrefs.blob.core.windows.net/gatt-specification-supplement/GATT_Specification_Supplement.pdf#3.136.3

        uint16_t timeOffset = 0;
        return bt_gatt_attr_read(conn, attr, buf, len, offset, &timeOffset, sizeof(timeOffset));
    }

    BT_GATT_SERVICE_DEFINE(bt_cts, BT_GATT_PRIMARY_SERVICE(BT_UUID_CTS),
                           BT_GATT_CHARACTERISTIC(BT_UUID_CTS_CURRENT_TIME,
                                                  BT_GATT_CHRC_READ | BT_GATT_CHRC_WRITE | BT_GATT_CHRC_NOTIFY,
                                                  BT_GATT_PERM_READ_AUTHEN | BT_GATT_PERM_WRITE_AUTHEN, readCurrentTime,
                                                  onCurrentTimeWrite, NULL),
                           BT_GATT_CCC(NULL, BT_GATT_PERM_READ_AUTHEN | BT_GATT_PERM_WRITE_AUTHEN),
                           BT_GATT_CHARACTERISTIC(BT_UUID_CTS_LOCAL_TIME_INFO, BT_GATT_CHRC_READ,
                                                  BT_GATT_PERM_READ_AUTHEN, readLocalTimeInfo, NULL, NULL));

} // namespace bt_cts
