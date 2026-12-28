#include "AnnunciationIds.h"
#include "IdsReadModel.h"
#include "bt_ids.h"
#include <control/bt_ids/InsulinDeliveryDevice.h>

#include <array>
#include <utils/IClock.h>
#include <utils/mutex.h>
#include <zephyr/bluetooth/att.h>
#include <zephyr/sys/byteorder.h>

#define LOG_LEVEL LOG_LEVEL_DBG
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_insulin_delivery_device);

namespace
{
    constexpr k_timeout_t INDICATION_RETRY = K_MSEC(100);
    constexpr int64_t RESERVATION_RETRY_MS = 10 * MSEC_PER_SEC;
    constexpr size_t MIN_REQUEST_LENGTH = 2U;
    constexpr size_t MAX_REQUEST_LENGTH = 17U; // Op code and the longest operand (IDS 4.5).

    /**
     * @brief One characteristic that can be indicated. Its buffer must stay untouched until the phone confirms.
     */
    struct Indication
    {
        struct bt_gatt_indicate_params params; ///< First member: the callbacks get a pointer to it.
        const struct bt_gatt_attr *attr;
        IdsPacket packet;
        bool inFlight;
        bool pending;
    };

    struct ValueIndication
    {
        uint8_t mask;
        const struct bt_uuid *uuid;
        IdsPacket (IdsReadModel::*encode)() const;
    };

    const struct bt_uuid_16 STATUS_UUID = BT_UUID_INIT_16(0x2b21);
    const struct bt_uuid_16 STATUS_CHANGED_UUID = BT_UUID_INIT_16(0x2b20);
    const struct bt_uuid_16 ANNUNCIATION_UUID = BT_UUID_INIT_16(0x2b22);
    const struct bt_uuid_16 STATUS_READER_UUID = BT_UUID_INIT_16(0x2b24);

    // The details first, so they are up to date when the phone is told that something changed.
    const std::array<ValueIndication, 3> VALUES = {{
        {IdsReadModel::STATUS, &STATUS_UUID.uuid, &IdsReadModel::status},
        {IdsReadModel::ANNUNCIATION, &ANNUNCIATION_UUID.uuid, &IdsReadModel::annunciation},
        {IdsReadModel::STATUS_CHANGED, &STATUS_CHANGED_UUID.uuid, &IdsReadModel::statusChanged},
    }};

    utils::mutex sMutex; // Guards everything below.
    IdsReadModel sModel;
    std::array<Indication, VALUES.size()> sValues{};
    Indication sReader{};
    struct bt_conn *sReaderConn = nullptr;
    bool sIdsStarted = false;        // Alarms can come in before init().
    AnnunciationIds sIds;            // Used by init() and afterwards only by the work item.
    int64_t sReservationRetryAt = 0; // Uptime in ms, 0 = no failed save. Only used by the work item.

    void indicationWorkHandler(struct k_work *work);
    K_WORK_DELAYABLE_DEFINE(sIndicationWork, indicationWorkHandler);

    void release(Indication &indication)
    {
        struct bt_conn *conn = nullptr;
        {
            utils::lock_guard lock(sMutex);
            indication.inFlight = false;
            if (&indication == &sReader)
            {
                conn = sReaderConn;
                sReaderConn = nullptr;
            }
        }
        if (conn != nullptr)
        {
            bt_conn_unref(conn);
        }
    }

    void onIndicationDone(struct bt_gatt_indicate_params *params)
    {
        release(*reinterpret_cast<Indication *>(params));
        (void)k_work_reschedule(&sIndicationWork, K_NO_WAIT);
    }

    /**
     * @brief Send a prepared indication. `inFlight` must already be set.
     * @return 0 when sent; `onIndicationDone` follows. Otherwise nothing was sent and no callback comes.
     */
    int send(struct bt_conn *conn, Indication &indication)
    {
        indication.params = {};
        indication.params.attr = indication.attr;
        indication.params.destroy = onIndicationDone;
        indication.params.data = indication.packet.data.data();
        indication.params.len = static_cast<uint16_t>(indication.packet.length);
        const int err = bt_gatt_indicate(conn, &indication.params);
        // Without a connection it goes to every phone: one may have failed while another still has to confirm. With
        // one, Zephyr counts a reference even when sending failed, so only the error says what happened.
        const bool partlySent = (conn == nullptr) && indication.params._ref > 0U;
        if (err != 0 && !partlySent && err != -ENOMEM && err != -ENOTCONN && err != -EINVAL && err != -EPERM)
        {
            LOG_WRN("Indication failed (err %d)", err);
        }
        return partlySent ? 0 : err;
    }

    /**
     * @brief Send a changed value to the phone.
     * @return True when it has to be tried again later.
     */
    bool sendValue(size_t index)
    {
        Indication &indication = sValues[index];
        {
            utils::lock_guard lock(sMutex);
            if (!indication.pending || indication.inFlight || indication.attr == nullptr)
            {
                return false;
            }
            indication.packet = (sModel.*VALUES[index].encode)();
            indication.pending = false;
            indication.inFlight = true;
        }
        const int err = send(nullptr, indication);
        if (err == 0)
        {
            return false;
        }
        release(indication);
        if (err != -ENOMEM)
        {
            return false; // Nobody is listening. The phone reads the value when it comes back.
        }
        utils::lock_guard lock(sMutex);
        indication.pending = true;
        return true;
    }

    /**
     * @brief Answer the phone's last request.
     * @return True when it has to be tried again later.
     */
    bool sendReaderResponse()
    {
        struct bt_conn *conn = nullptr;
        {
            utils::lock_guard lock(sMutex);
            if (!sReader.pending || sReaderConn == nullptr)
            {
                return false;
            }
            sReader.pending = false;
            sReader.inFlight = true;
            conn = bt_conn_ref(sReaderConn);
        }
        const int err = send(conn, sReader);
        bt_conn_unref(conn);
        if (err == -ENOMEM)
        {
            utils::lock_guard lock(sMutex);
            sReader.inFlight = false;
            sReader.pending = true;
            return true;
        }
        if (err != 0)
        {
            release(sReader); // The phone left or stopped listening. Allow the next request.
        }
        return false;
    }

    /**
     * @brief Keep enough annunciation IDs reserved.
     * @details After a failure it waits, also when this is called more often, so flash is not written all the time.
     * @return Milliseconds until it has to be tried again, or 0 when nothing is left to do.
     */
    int64_t reserveAnnunciationIds()
    {
        const int64_t now = k_uptime_get();
        if (sReservationRetryAt > now)
        {
            return sReservationRetryAt - now;
        }
        uint16_t used = 0U;
        {
            utils::lock_guard lock(sMutex);
            if (!sIdsStarted)
            {
                return 0;
            }
            used = sModel.annunciationIdsUsed();
        }
        const bool reserved = sIds.reserve(used); // Flash is slow: not while holding the lock.
        sReservationRetryAt = reserved ? 0 : now + RESERVATION_RETRY_MS;
        return reserved ? 0 : RESERVATION_RETRY_MS;
    }

    void indicationWorkHandler(struct k_work *work)
    {
        ARG_UNUSED(work);
        bool retry = sendReaderResponse();
        for (size_t i = 0U; i < sValues.size(); ++i)
        {
            retry = sendValue(i) || retry;
        }
        const int64_t reservationDelayMs = reserveAnnunciationIds();
        if (retry || reservationDelayMs > 0)
        {
            (void)k_work_schedule(&sIndicationWork, retry ? INDICATION_RETRY : K_MSEC(reservationDelayMs));
        }
    }

    template <typename Update> void updateModel(Update update)
    {
        uint8_t changed = 0U;
        {
            utils::lock_guard lock(sMutex);
            changed = update(sModel);
            for (size_t i = 0U; i < sValues.size(); ++i)
            {
                sValues[i].pending = sValues[i].pending || (changed & VALUES[i].mask) != 0U;
            }
        }
        if (changed != 0U)
        {
            (void)k_work_reschedule(&sIndicationWork, K_NO_WAIT);
        }
    }

    ssize_t readValue(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf, uint16_t len, uint16_t offset,
                      IdsPacket (IdsReadModel::*encode)() const)
    {
        IdsPacket packet{};
        {
            utils::lock_guard lock(sMutex);
            packet = (sModel.*encode)();
        }
        return bt_gatt_attr_read(conn, attr, buf, len, offset, packet.data.data(),
                                 static_cast<uint16_t>(packet.length));
    }

    const struct bt_gatt_attr *findValue(const struct bt_uuid *uuid)
    {
        const bt_gatt_service_static &service = bt_ids::getService();
        const struct bt_gatt_attr *attr =
            bt_gatt_find_by_uuid(service.attrs, static_cast<uint16_t>(service.attr_count), uuid);
        if (attr == nullptr)
        {
            LOG_ERR("IDS characteristic not found");
        }
        return attr;
    }
} // namespace

InsulinDeliveryDevice::InsulinDeliveryDevice() {}

InsulinDeliveryDevice::~InsulinDeliveryDevice() {}

void InsulinDeliveryDevice::init()
{
    LOG_DBG("Initializing IDS device");
    uint16_t used = 0U;
    {
        utils::lock_guard lock(sMutex);
        used = sModel.annunciationIdsUsed();
    }
    const uint16_t firstId = sIds.start(used);
    {
        utils::lock_guard lock(sMutex);
        sIdsStarted = true;
        sModel.setFirstAnnunciationId(firstId);
        for (size_t i = 0U; i < sValues.size(); ++i)
        {
            sValues[i].attr = findValue(VALUES[i].uuid);
        }
        sReader.attr = findValue(&STATUS_READER_UUID.uuid);
    }
    bt_ids::init(*this);
    (void)k_work_reschedule(&sIndicationWork, K_NO_WAIT);
}

void InsulinDeliveryDevice::onIddStatusUpdated(const PumpStatus &status)
{
    updateModel([&status](IdsReadModel &model) { return model.onPumpStatus(status); });
}

void InsulinDeliveryDevice::onTherapySnapshot(const PumpTherapySnapshot &snapshot)
{
    updateModel([&snapshot](IdsReadModel &model) { return model.onTherapySnapshot(snapshot); });
}

void InsulinDeliveryDevice::onIddAnnunciationStatusUpdated(const AnnunciationType &annunciation, bool cancel)
{
    updateModel([annunciation, cancel](IdsReadModel &model) { return model.onAnnunciation(annunciation, cancel); });
}

void InsulinDeliveryDevice::onAlarmAcknowledged(AnnunciationType annunciation)
{
    updateModel([annunciation](IdsReadModel &model) { return model.onAcknowledge(annunciation); });
}

ssize_t InsulinDeliveryDevice::onReadIddStatusChanged(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
                                                      uint16_t len, uint16_t offset)
{
    return readValue(conn, attr, buf, len, offset, &IdsReadModel::statusChanged);
}

ssize_t InsulinDeliveryDevice::onReadIddStatus(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
                                               uint16_t len, uint16_t offset)
{
    return readValue(conn, attr, buf, len, offset, &IdsReadModel::status);
}

ssize_t InsulinDeliveryDevice::onReadIddAnnunciationStatus(struct bt_conn *conn, const struct bt_gatt_attr *attr,
                                                           void *buf, uint16_t len, uint16_t offset)
{
    return readValue(conn, attr, buf, len, offset, &IdsReadModel::annunciation);
}

ssize_t InsulinDeliveryDevice::onReadIddFeatures(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
                                                 uint16_t len, uint16_t offset)
{
    const IdsPacket packet = IdsReadModel::features();
    return bt_gatt_attr_read(conn, attr, buf, len, offset, packet.data.data(), static_cast<uint16_t>(packet.length));
}

ssize_t InsulinDeliveryDevice::onWriteIddStatusReaderControlPoint(struct bt_conn *conn, const struct bt_gatt_attr *attr,
                                                                  const void *buf, uint16_t len, uint16_t offset,
                                                                  uint8_t flags)
{
    ARG_UNUSED(flags);
    if (offset != 0U)
    {
        return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
    }
    if (buf == nullptr || len < MIN_REQUEST_LENGTH || len > MAX_REQUEST_LENGTH)
    {
        return BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN);
    }
    if (!bt_gatt_is_subscribed(conn, attr, BT_GATT_CCC_INDICATE))
    {
        return BT_GATT_ERR(BT_ATT_ERR_CCC_IMPROPER_CONF);
    }
    {
        utils::lock_guard lock(sMutex);
        if (sReaderConn != nullptr)
        {
            return BT_GATT_ERR(BT_ATT_ERR_PROCEDURE_IN_PROGRESS);
        }
        const SystemClock clock{};
        sReader.packet = sModel.handleStatusReader(static_cast<const uint8_t *>(buf), len, clock.now());
        sReader.pending = true;
        sReaderConn = bt_conn_ref(conn);
    }
    (void)k_work_reschedule(&sIndicationWork, K_NO_WAIT);
    return len;
}

ssize_t InsulinDeliveryDevice::onWriteCommandControlPoint(struct bt_conn *conn, const struct bt_gatt_attr *attr,
                                                          const void *buf, uint16_t len, uint16_t offset, uint8_t flags)
{
    // TODO: Implement the function
    return BT_GATT_ERR(BT_ATT_ERR_NOT_SUPPORTED);
}

ssize_t InsulinDeliveryDevice::onWriteIddRecordAccessControlPoint(struct bt_conn *conn, const struct bt_gatt_attr *attr,
                                                                  const void *buf, uint16_t len, uint16_t offset,
                                                                  uint8_t flags)
{
    // TODO: Implement the function
    return BT_GATT_ERR(BT_ATT_ERR_NOT_SUPPORTED);
}
