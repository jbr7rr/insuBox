#include "bt_cts.h"
#include "CurrentTimeCodec.h"
#include "CurrentTimeWriter.h"

#include <algorithm>
#include <control/CtsEnums.h>
#include <utils/IClock.h>
#include <utils/mutex.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>

#define LOG_LEVEL LOG_LEVEL_DBG
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_bt_cts);

namespace bt_cts
{
    static EventDispatcher *sDispatcher = nullptr;

    static utils::mutex sMutex; // Guards the time zone and last local offset, shared by PumpService and BLE
    static TimeZoneSetting sTimeZone{};
    static LocalTimeValue sLastLocalTime{};
    static bool sHasLastLocalTime = false;
    static atomic_t sPendingAdjustReason = ATOMIC_INIT(0);
    static atomic_t sLastAdjustReason = ATOMIC_INIT(0);

    static void notifyWorkHandler(struct k_work *work);
    K_WORK_DEFINE(sNotifyWork, notifyWorkHandler);
    static void dstWorkHandler(struct k_work *work);
    K_WORK_DELAYABLE_DEFINE(sDstWork, dstWorkHandler);

    static constexpr int64_t MAX_DST_SLEEP_SECONDS = 24 * 3600;

    static void scheduleDstCheck(const TimeZoneSetting &timeZone, time_t now)
    {
        if (!timeZone.isValid() || timeZone.source != TimeZoneSource::PLACE)
        {
            (void)k_work_cancel_delayable(&sDstWork);
            return;
        }
        const time_t next = local_time::nextOffsetChange(timeZone.zone(), now);
        if (next <= now)
        {
            (void)k_work_cancel_delayable(&sDstWork);
            return;
        }
        const int64_t deltaSec = std::min<int64_t>(static_cast<int64_t>(next - now), MAX_DST_SLEEP_SECONDS);
        (void)k_work_reschedule(&sDstWork, K_SECONDS(deltaSec));
    }

    static TimeZoneSetting currentTimeZone()
    {
        utils::lock_guard lock(sMutex);
        return sTimeZone;
    }

    static void scheduleNotification(uint8_t adjustReason)
    {
        if (adjustReason == 0U)
        {
            return;
        }
        atomic_set(&sLastAdjustReason, static_cast<atomic_val_t>(adjustReason));
        (void)atomic_or(&sPendingAdjustReason, static_cast<atomic_val_t>(adjustReason));
        (void)k_work_submit(&sNotifyWork);
    }

    static void checkAutomaticDstChange(time_t now)
    {
        bool dstChanged = false;
        {
            utils::lock_guard lock(sMutex);
            if (!sTimeZone.isValid())
            {
                return;
            }
            const LocalTimeValue current = encodeLocalTime(sTimeZone, now);
            if (sHasLastLocalTime && current[0] == sLastLocalTime[0] && current[1] != sLastLocalTime[1])
            {
                dstChanged = true;
            }
            sLastLocalTime = current;
            sHasLastLocalTime = true;
        }
        if (dstChanged)
        {
            scheduleNotification(static_cast<uint8_t>(CtsAdjustReason::CHANGE_OF_DST_OFFSET));
        }
    }

    void update(const TimeZoneSetting &timeZone)
    {
        bool sameZone = false;
        const time_t now = SystemClock{}.now();
        {
            utils::lock_guard lock(sMutex);
            sameZone = timeZone.isSameZone(sTimeZone);
            sTimeZone = timeZone;
            if (!sameZone)
            {
                sLastLocalTime = encodeLocalTime(timeZone, now);
                sHasLastLocalTime = timeZone.isValid();
            }
        }
        if (sameZone)
        {
            checkAutomaticDstChange(now);
        }
        scheduleDstCheck(timeZone, now);
    }

    void init(EventDispatcher &dispatcher)
    {
        sDispatcher = &dispatcher;
        LOG_DBG("Initializing CTS service");
    }

    static ssize_t readCurrentTime(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf, uint16_t len,
                                   uint16_t offset)
    {
        const time_t now = SystemClock{}.now();
        checkAutomaticDstChange(now);
        const auto reason = static_cast<uint8_t>(atomic_get(&sLastAdjustReason));
        const auto value = encodeCurrentTime(now, currentTimeZone(), reason);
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
            return BT_GATT_ERR(static_cast<uint8_t>(CtsAttError::DATA_FIELD_IGNORED));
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
        const time_t now = SystemClock{}.now();
        const TimeZoneSetting timeZone = currentTimeZone();
        const auto value = encodeCurrentTime(now, timeZone, reason);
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

    void notifyCurrentTime(uint8_t adjustReason)
    {
        const time_t now = SystemClock{}.now();
        {
            utils::lock_guard lock(sMutex);
            if (sTimeZone.isValid())
            {
                sLastLocalTime = encodeLocalTime(sTimeZone, now);
                sHasLastLocalTime = true;
            }
        }
        scheduleNotification(adjustReason);
        scheduleDstCheck(currentTimeZone(), now);
    }

    static void dstWorkHandler(struct k_work *work)
    {
        ARG_UNUSED(work);
        const time_t now = SystemClock{}.now();
        checkAutomaticDstChange(now);
        scheduleDstCheck(currentTimeZone(), now);
    }

} // namespace bt_cts
