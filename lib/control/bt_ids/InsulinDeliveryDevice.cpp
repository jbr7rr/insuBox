#include "AnnunciationIds.h"
#include "HistoryExport.h"
#include "IdsCommandHandler.h"
#include "IdsReadModel.h"
#include "bt_ids.h"
#include <ble/BlePairingPolicy.h>
#include <ble/BleServiceMessages.h>
#include <control/bt_ids/InsulinDeliveryDevice.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <optional>
#include <type_traits>
#include <utils/IClock.h>
#include <utils/mutex.h>
#include <zephyr/bluetooth/att.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/byteorder.h>

#define LOG_LEVEL LOG_LEVEL_DBG
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_insulin_delivery_device);

namespace
{
    constexpr k_timeout_t INDICATION_RETRY = K_MSEC(100);
    constexpr int64_t RESERVATION_RETRY_MS = 10 * MSEC_PER_SEC;
    constexpr size_t MIN_REQUEST_LENGTH = 2U;
    constexpr size_t MAX_REQUEST_LENGTH = 17U;                  // Op code and the longest operand (IDS 4.5 and 4.6).
    constexpr int64_t PROCEDURE_TIMEOUT_MS = 30 * MSEC_PER_SEC; // IDS 3.11.3
    constexpr size_t RECORDS_PER_RUN = 4U; // Leaves the system work queue free for others in between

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

    const struct bt_uuid_16 STATUS_UUID = BT_UUID_INIT_16(BT_UUID_IDS_IDD_STATUS_VAL);
    const struct bt_uuid_16 STATUS_CHANGED_UUID = BT_UUID_INIT_16(BT_UUID_IDS_IDD_STATUS_CHANGED_VAL);
    const struct bt_uuid_16 ANNUNCIATION_UUID = BT_UUID_INIT_16(BT_UUID_IDS_IDD_ANNUNCIATION_STATUS_VAL);
    constexpr char FEATURES_ACK_KEY[] = "ids/feat_ack";
    constexpr size_t FEATURES_PACKET_LENGTH = 8U;
    const struct bt_uuid_16 FEATURES_UUID = BT_UUID_INIT_16(BT_UUID_IDS_IDD_FEATURES_VAL);
#ifdef CONFIG_IB_SHELL
    constexpr uint32_t MAX_FEATURE_FLAGS = 0x00FFFFFFU;
#endif
    const struct bt_uuid_16 STATUS_READER_UUID = BT_UUID_INIT_16(BT_UUID_IDS_IDD_STATUS_READER_CONTROL_POINT_VAL);
    const struct bt_uuid_16 COMMAND_UUID = BT_UUID_INIT_16(BT_UUID_IDS_COMMAND_CONTROL_POINT_VAL);
    const struct bt_uuid_16 COMMAND_DATA_UUID = BT_UUID_INIT_16(BT_UUID_IDS_COMMAND_DATA_VAL);
    const struct bt_uuid_16 RECORD_ACCESS_UUID = BT_UUID_INIT_16(BT_UUID_IDS_IDD_RECORD_ACCESS_CONTROL_POINT_VAL);
    const struct bt_uuid_16 HISTORY_DATA_UUID = BT_UUID_INIT_16(BT_UUID_IDS_IDD_HISTORY_DATA_VAL);

    // The details first, so they are up to date when the phone is told that something changed.
    const std::array<ValueIndication, 3> VALUES = {{
        {IdsReadModel::STATUS, &STATUS_UUID.uuid, &IdsReadModel::status},
        {IdsReadModel::ANNUNCIATION, &ANNUNCIATION_UUID.uuid, &IdsReadModel::annunciation},
        {IdsReadModel::STATUS_CHANGED, &STATUS_CHANGED_UUID.uuid, &IdsReadModel::statusChanged},
    }};

    utils::mutex sMutex; // Guards everything below.
    IdsReadModel sModel;
    std::array<Indication, VALUES.size()> sValues{};
    Indication sFeatures{};
    std::optional<std::array<uint8_t, FEATURES_PACKET_LENGTH>> sConfirmedFeatures{};
    std::array<uint8_t, FEATURES_PACKET_LENGTH> sFeaturesToSave{};
    bool sFeaturesPendingSave = false;
    bool sFeaturesPendingReconnect = false;
    int64_t sFeaturesSaveRetryAt = 0; // Uptime in ms, 0 = no failed save. Only used by the work item.
#ifdef CONFIG_IB_SHELL
    std::optional<uint32_t> sFeaturesOverrideFlags{};
#endif
    IdsCommandHandler sHandler;
    Indication sReader{};
    Indication sCommand{};
    bool sFlightModePendingConfirm = false;
    HistoryExport sExport;
    Indication sRecordAccess{};
    const struct bt_gatt_attr *sHistoryDataAttr = nullptr;
    bool sStopTookOver = false;               // The procedure is a stop that ended the export of `sRecordAccess`.
    struct bt_conn *sProcedureConn = nullptr; // Set while a procedure runs, on any control point (IDS 3.11.1).
    int64_t sProcedureStart = 0;              // Uptime in ms.
    uint32_t sProcedureNumber = 0U;           // Tells the work item that its procedure was replaced.
    const struct bt_gatt_attr *sCommandDataAttr = nullptr;
    size_t sDataNext = 0U;
    size_t sDataEnd = 0U;
    EventDispatcher *sDispatcher = nullptr; // Set once by init().
    bool sIdsStarted = false;               // Alarms can come in before init().
    AnnunciationIds sIds;                   // Used by init() and afterwards only by the work item.
    int64_t sReservationRetryAt = 0;        // Uptime in ms, 0 = no failed save. Only used by the work item.

    void indicationWorkHandler(struct k_work *work);
    K_WORK_DELAYABLE_DEFINE(sIndicationWork, indicationWorkHandler);

    /// The caller holds `sMutex`.
    bool ownsProcedureLocked(const Indication &indication)
    {
        return &indication == &sReader || &indication == &sCommand || (&indication == &sRecordAccess && !sStopTookOver);
    }

    /// Check whether the last response of the procedure still uses its buffer. The caller holds `sMutex`.
    bool isResponseOnItsWayLocked()
    {
        return sReader.inFlight || sCommand.inFlight || (sRecordAccess.inFlight && !sStopTookOver);
    }

    void release(Indication &indication)
    {
        struct bt_conn *conn = nullptr;
        {
            utils::lock_guard lock(sMutex);
            indication.inFlight = false;
            if (ownsProcedureLocked(indication))
            {
                conn = sProcedureConn;
                sProcedureConn = nullptr;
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
    int send(struct bt_conn *conn, Indication &indication, bt_gatt_indicate_func_t onConfirm = nullptr)
    {
        indication.params = {};
        indication.params.attr = indication.attr;
        indication.params.func = onConfirm;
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

    IdsPacket currentFeaturesLocked()
    {
#ifdef CONFIG_IB_SHELL
        if (sFeaturesOverrideFlags.has_value())
        {
            return IdsReadModel::featuresWithFlags(*sFeaturesOverrideFlags);
        }
#endif
        return IdsReadModel::features();
    }

    std::array<uint8_t, FEATURES_PACKET_LENGTH> toFeaturesBytes(const IdsPacket &packet)
    {
        std::array<uint8_t, FEATURES_PACKET_LENGTH> bytes{};
        if (packet.length == FEATURES_PACKET_LENGTH)
        {
            std::copy_n(packet.data.begin(), FEATURES_PACKET_LENGTH, bytes.begin());
        }
        return bytes;
    }

    void onFeaturesIndicated(struct bt_conn *conn, struct bt_gatt_indicate_params *params, uint8_t err)
    {
        ARG_UNUSED(conn);
        ARG_UNUSED(params);
        if (err != 0U)
        {
            return;
        }
        {
            utils::lock_guard lock(sMutex);
            const auto confirmed = toFeaturesBytes(sFeatures.packet);
            sConfirmedFeatures = confirmed;
            sFeaturesToSave = confirmed;
            sFeaturesPendingSave = true;
            sFeaturesPendingReconnect = (confirmed != toFeaturesBytes(currentFeaturesLocked()));
        }
        (void)k_work_reschedule(&sIndicationWork, K_NO_WAIT);
    }

    bool sendFeatures()
    {
        {
            utils::lock_guard lock(sMutex);
            if (!sFeatures.pending || sFeatures.inFlight || sFeatures.attr == nullptr)
            {
                return false;
            }
            sFeatures.packet = currentFeaturesLocked();
            sFeatures.pending = false;
            sFeatures.inFlight = true;
        }
        const int err = send(nullptr, sFeatures, onFeaturesIndicated);
        if (err == 0)
        {
            return false;
        }
        release(sFeatures);
        utils::lock_guard lock(sMutex);
        if (err == -ENOMEM)
        {
            sFeatures.pending = true;
            return true;
        }
        // No subscribed connection right now; indicate once the bonded peer reconnects.
        sFeaturesPendingReconnect = true;
        return false;
    }

    int64_t saveConfirmedFeatures()
    {
        const int64_t now = k_uptime_get();
        if (sFeaturesSaveRetryAt > now)
        {
            return sFeaturesSaveRetryAt - now;
        }
        std::array<uint8_t, FEATURES_PACKET_LENGTH> toSave{};
        {
            utils::lock_guard lock(sMutex);
            if (!sFeaturesPendingSave)
            {
                return 0;
            }
            toSave = sFeaturesToSave;
        }
        const int err = settings_save_one(FEATURES_ACK_KEY, toSave.data(), toSave.size());
        if (err != 0)
        {
            LOG_ERR("Failed to save confirmed IDD Features (err %d)", err);
            sFeaturesSaveRetryAt = now + RESERVATION_RETRY_MS;
            return RESERVATION_RETRY_MS;
        }
        sFeaturesSaveRetryAt = 0;
        utils::lock_guard lock(sMutex);
        if (sFeaturesToSave == toSave)
        {
            sFeaturesPendingSave = false;
        }
        return 0;
    }

    /**
     * @brief Notify what the running command has to send before its response.
     * @return True when it has to be tried again later.
     */
    bool sendCommandData()
    {
        while (true)
        {
            struct bt_conn *conn = nullptr;
            IdsPacket packet{};
            uint32_t procedure = 0U;
            {
                utils::lock_guard lock(sMutex);
                procedure = sProcedureNumber;
                if (sProcedureConn == nullptr || sDataNext >= sDataEnd)
                {
                    return false;
                }
                packet = sHandler.dataPacket(sDataNext);
                conn = bt_conn_ref(sProcedureConn);
            }
            const int err =
                bt_gatt_notify(conn, sCommandDataAttr, packet.data.data(), static_cast<uint16_t>(packet.length));
            bt_conn_unref(conn);
            if (err == -ENOMEM)
            {
                return true;
            }
            utils::lock_guard lock(sMutex);
            if (procedure != sProcedureNumber || sProcedureConn == nullptr)
            {
                return false; // Abandoned in the meantime
            }
            ++sDataNext;
            if (err != 0)
            {
                sDataNext = sDataEnd;
                sCommand.packet = ids_command_codec::responseCode(
                    sys_get_le16(&sCommand.packet.data[ids_command_codec::OP_CODE_LENGTH]),
                    CommandResponse::PROCEDURE_NOT_COMPLETED);
            }
        }
    }

    int persistFlightMode(bool enable)
    {
        if (!IS_ENABLED(CONFIG_SETTINGS))
        {
            return 0;
        }
        const uint8_t value = enable ? 1U : 0U;
        return settings_save_one(ble_pairing_policy::FLIGHT_MODE_SETTING_KEY, &value, sizeof(value));
    }

    void onFlightModeIndicated(struct bt_conn *conn, struct bt_gatt_indicate_params *params, uint8_t err)
    {
        ARG_UNUSED(conn);
        ARG_UNUSED(params);
        bool trigger = false;
        {
            utils::lock_guard lock(sMutex);
            trigger = sFlightModePendingConfirm;
            sFlightModePendingConfirm = false;
        }
        if (!trigger)
        {
            return;
        }
        if (err == 0U && sDispatcher != nullptr)
        {
            sDispatcher->dispatch<BtFlightModeRequest>({true, true});
            return;
        }
        // Indication was not confirmed by the phone: revert pre-persisted flight mode flag.
        (void)persistFlightMode(false);
    }

    /**
     * @brief Answer the phone's last request.
     * @return True when it has to be tried again later.
     */
    bool sendResponse(Indication &indication)
    {
        struct bt_conn *conn = nullptr;
        bt_gatt_indicate_func_t onConfirm = nullptr;
        {
            utils::lock_guard lock(sMutex);
            if (!indication.pending || sProcedureConn == nullptr)
            {
                return false;
            }
            // A pump reply can queue Command Data after the worker's sendCommandData() check.
            if (&indication == &sCommand && sDataNext < sDataEnd)
            {
                return true;
            }
            indication.pending = false;
            indication.inFlight = true;
            if (&indication == &sCommand && sFlightModePendingConfirm)
            {
                onConfirm = onFlightModeIndicated;
            }
            conn = bt_conn_ref(sProcedureConn);
        }
        const int err = send(conn, indication, onConfirm);
        bt_conn_unref(conn);
        if (err == -ENOMEM)
        {
            utils::lock_guard lock(sMutex);
            indication.inFlight = false;
            indication.pending = true;
            return true;
        }
        if (err != 0)
        {
            if (onConfirm != nullptr)
            {
                {
                    utils::lock_guard lock(sMutex);
                    sFlightModePendingConfirm = false;
                }
                (void)persistFlightMode(false);
            }
            release(indication); // The phone left or stopped listening. Allow the next request.
        }
        return false;
    }

    void onRecordsSent(struct bt_conn *conn, void *userData)
    {
        ARG_UNUSED(conn);
        ARG_UNUSED(userData);
        (void)k_work_reschedule(&sIndicationWork, K_NO_WAIT);
    }

    int notifyRecord(struct bt_conn *conn, const IdsPacket &packet, bool continueWhenSent)
    {
        struct bt_gatt_notify_params params{};
        params.attr = sHistoryDataAttr;
        params.data = packet.data.data();
        params.len = static_cast<uint16_t>(packet.length);
        params.func = continueWhenSent ? onRecordsSent : nullptr;
        return bt_gatt_notify_cb(conn, &params);
    }

    /**
     * @brief Do the next steps of a history request. `onRecordsSent()` or the next page continues it.
     * @return True when it has to be tried again later.
     */
    bool sendHistory()
    {
        for (size_t sent = 1U; sent <= RECORDS_PER_RUN; ++sent)
        {
            HistoryExport::Step step{};
            struct bt_conn *conn = nullptr;
            uint32_t procedure = 0U;
            {
                utils::lock_guard lock(sMutex);
                step = (sProcedureConn != nullptr) ? sExport.next() : step;
                procedure = sProcedureNumber;
                if (step.action == HistoryExport::Action::RESPOND)
                {
                    sRecordAccess.packet = step.packet;
                    sRecordAccess.pending = true;
                }
                conn = (step.action == HistoryExport::Action::SEND_RECORD) ? bt_conn_ref(sProcedureConn) : nullptr;
            }
            if (step.action == HistoryExport::Action::REQUEST_PAGE)
            {
                sDispatcher->dispatch(RequestHistoryPage{step.firstSequence});
                return false;
            }
            if (conn == nullptr)
            {
                return sendResponse(sRecordAccess);
            }
            const int err = notifyRecord(conn, step.packet, sent == RECORDS_PER_RUN);
            bt_conn_unref(conn);
            if (err == -ENOMEM)
            {
                return true;
            }
            utils::lock_guard lock(sMutex);
            if (procedure != sProcedureNumber || sProcedureConn == nullptr)
            {
                return false; // Ended in the meantime
            }
            if (err != 0)
            {
                sExport.fail();
                (void)k_work_reschedule(&sIndicationWork, K_NO_WAIT);
                return false;
            }
            sExport.recordSent();
            sProcedureStart = k_uptime_get();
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

    bool hasPendingValue()
    {
        utils::lock_guard lock(sMutex);
        for (const Indication &indication : sValues)
        {
            if (indication.pending)
            {
                return true;
            }
        }
        return false;
    }

    void indicationWorkHandler(struct k_work *work)
    {
        ARG_UNUSED(work);
        bool retry = false;
        // Pending status/annunciation indications go before control-point responses (IDS.TS.p1 RCP/BV-01-C,
        // CCP/BV-01-C).
        for (size_t i = 0U; i < sValues.size(); ++i)
        {
            retry = sendValue(i) || retry;
        }
        retry = sendFeatures() || retry;
        // Defer responses until required value indications are queued (not stuck on -ENOMEM or an older in-flight
        // indication).
        if (!retry && !hasPendingValue())
        {
            retry = sendResponse(sReader) || retry;
            // The response comes after the last notification, and the end of an export before the stop that ended it
            retry = (sendHistory() || sendCommandData() || sendResponse(sCommand)) || retry;
        }
        else
        {
            retry = true;
        }
        const int64_t reservationDelayMs = reserveAnnunciationIds();
        const int64_t featuresSaveDelayMs = saveConfirmedFeatures();
        int64_t nextSaveDelayMs = reservationDelayMs;
        if (featuresSaveDelayMs > 0 && (nextSaveDelayMs == 0 || featuresSaveDelayMs < nextSaveDelayMs))
        {
            nextSaveDelayMs = featuresSaveDelayMs;
        }
        if (retry || nextSaveDelayMs > 0)
        {
            (void)k_work_schedule(&sIndicationWork, retry ? INDICATION_RETRY : K_MSEC(nextSaveDelayMs));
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

    /**
     * @brief End a procedure whose response is not on its way. The caller holds `sMutex`.
     */
    void abandonProcedureLocked()
    {
        sReader.pending = false;
        sCommand.pending = false;
        sRecordAccess.pending = false;
        sExport.reset();
        sDataNext = 0U;
        sDataEnd = 0U;
        sHandler.abandon();
        bt_conn_unref(sProcedureConn);
        sProcedureConn = nullptr;
    }

    /**
     * @brief Check a write to a control point.
     * @return 0 or a `BT_GATT_ERR` code.
     */
    ssize_t checkRequest(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf, uint16_t len,
                         uint16_t offset)
    {
        if (offset != 0U)
        {
            return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
        }
        if (buf == nullptr || len < MIN_REQUEST_LENGTH || len > MAX_REQUEST_LENGTH)
        {
            return BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN);
        }
        return bt_gatt_is_subscribed(conn, attr, BT_GATT_CCC_INDICATE) ? 0 : BT_GATT_ERR(BT_ATT_ERR_CCC_IMPROPER_CONF);
    }

    /**
     * @brief Claim the control points for one procedure. The caller holds `sMutex`.
     * @return False while another procedure runs.
     */
    bool startProcedureLocked(struct bt_conn *conn)
    {
        const int64_t now = k_uptime_get();
        // An indication on its way still uses its buffer. Bluetooth itself ends that one after 30 s
        const bool isTimedOut = !isResponseOnItsWayLocked() && now - sProcedureStart >= PROCEDURE_TIMEOUT_MS;
        if (sProcedureConn != nullptr && isTimedOut)
        {
            LOG_WRN("The phone got no answer in time");
            abandonProcedureLocked();
        }
        if (sProcedureConn != nullptr)
        {
            return false;
        }
        sProcedureConn = bt_conn_ref(conn);
        sProcedureStart = now;
        ++sProcedureNumber;
        return true;
    }

    /**
     * @brief End a history export of this phone, so its stop command does not have to wait. The caller holds `sMutex`.
     */
    void endExportForStopLocked(struct bt_conn *conn)
    {
        const bool isAnswered = !sStopTookOver && (sRecordAccess.pending || sRecordAccess.inFlight);
        if (sProcedureConn == nullptr || sProcedureConn != conn || (!sExport.isRunning() && !isAnswered))
        {
            return;
        }
        if (sExport.isRunning())
        {
            sExport.fail();
            sRecordAccess.packet = sExport.next().packet;
            sRecordAccess.pending = true;
        }
        sStopTookOver = true;
        bt_conn_unref(sProcedureConn);
        sProcedureConn = nullptr;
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

    /// Resolve IDS GATT characteristic attributes. Caller holds `sMutex`.
    void resolveGattAttributesLocked()
    {
        if (!bt_is_ready())
        {
            return;
        }
        for (size_t i = 0U; i < sValues.size(); ++i)
        {
            sValues[i].attr = findValue(VALUES[i].uuid);
        }
        sFeatures.attr = findValue(&FEATURES_UUID.uuid);
        sReader.attr = findValue(&STATUS_READER_UUID.uuid);
        sCommand.attr = findValue(&COMMAND_UUID.uuid);
        sCommandDataAttr = findValue(&COMMAND_DATA_UUID.uuid);
        sRecordAccess.attr = findValue(&RECORD_ACCESS_UUID.uuid);
        sHistoryDataAttr = findValue(&HISTORY_DATA_UUID.uuid);
    }
} // namespace

InsulinDeliveryDevice::InsulinDeliveryDevice() {}

InsulinDeliveryDevice::~InsulinDeliveryDevice() {}

void InsulinDeliveryDevice::init(EventDispatcher &dispatcher)
{
    LOG_DBG("Initializing IDS device");
    uint16_t used = 0U;
    {
        utils::lock_guard lock(sMutex);
        used = sModel.annunciationIdsUsed();
    }
    const uint16_t firstId = sIds.start(used);
    std::array<uint8_t, FEATURES_PACKET_LENGTH> storedFeatures{};
    const ssize_t featuresLen = settings_load_one(FEATURES_ACK_KEY, storedFeatures.data(), storedFeatures.size());
    const bool hasStoredFeatures = (featuresLen == static_cast<ssize_t>(storedFeatures.size()));
    if (!hasStoredFeatures && featuresLen != 0 && featuresLen != -ENOENT)
    {
        LOG_ERR("Failed to load confirmed IDD Features (err %d)", static_cast<int>(featuresLen));
    }
    {
        utils::lock_guard lock(sMutex);
        sIdsStarted = true;
        sDispatcher = &dispatcher;
        sModel.setFirstAnnunciationId(firstId);
        sFeatures.pending = false;
        sFeaturesPendingSave = false;
        sFeaturesSaveRetryAt = 0;
        if (hasStoredFeatures)
        {
            sConfirmedFeatures = storedFeatures;
            sFeaturesPendingReconnect = (storedFeatures != toFeaturesBytes(currentFeaturesLocked()));
        }
        else
        {
            sConfirmedFeatures = std::nullopt;
            sFeaturesPendingReconnect = false;
        }
        resolveGattAttributesLocked();
    }
    (void)dispatcher.subscribe<BtFlightModeStateChanged>([](const BtFlightModeStateChanged &state) {
        if (state.enabled)
        {
            return;
        }
        {
            utils::lock_guard lock(sMutex);
            resolveGattAttributesLocked();
        }
        (void)k_work_reschedule(&sIndicationWork, K_NO_WAIT);
    });
    dispatcher.dispatch(AnnunciationIdBaseUpdated{firstId});
    bt_ids::init(*this);
    (void)k_work_reschedule(&sIndicationWork, K_NO_WAIT);
}

void InsulinDeliveryDevice::onTherapySnapshot(const PumpTherapySnapshot &snapshot)
{
    updateModel([&snapshot](IdsReadModel &model) { return model.onTherapySnapshot(snapshot); });
}

void InsulinDeliveryDevice::onRequestAnswer(const RequestAnswer &answer)
{
    {
        utils::lock_guard lock(sMutex);
        sModel.onBolusAnswer(answer);
        const IdsPacket response = sHandler.onAnswer(answer, sModel.pump());
        if (response.length == 0U || sProcedureConn == nullptr)
        {
            return;
        }
        sCommand.packet = response;
        sCommand.pending = true;
    }
    (void)k_work_reschedule(&sIndicationWork, K_NO_WAIT);
}

void InsulinDeliveryDevice::onBasalTemplateView(const BasalTemplateView &view)
{
    {
        utils::lock_guard lock(sMutex);
        if (sProcedureConn == nullptr)
        {
            return;
        }
        const auto outcome = sHandler.onTemplateView(view);
        if (outcome.response.length == 0U)
        {
            return;
        }
        sDataNext = 0U;
        sDataEnd = outcome.dataPackets;
        sCommand.packet = outcome.response;
        sCommand.pending = true;
    }
    (void)k_work_reschedule(&sIndicationWork, K_NO_WAIT);
}

void InsulinDeliveryDevice::onBolusProgress(const BolusProgressUpdate &update)
{
    utils::lock_guard lock(sMutex);
    sModel.onBolusProgress(update);
}

void InsulinDeliveryDevice::onHistoryPage(const HistoryPage &page)
{
    {
        utils::lock_guard lock(sMutex);
        sExport.onPage(page);
    }
    (void)k_work_reschedule(&sIndicationWork, K_NO_WAIT);
}

void InsulinDeliveryDevice::onPhoneDisconnected(struct bt_conn *conn)
{
    utils::lock_guard lock(sMutex);
    // A response that is on its way is released by its own callback
    if (sProcedureConn != nullptr && sProcedureConn == conn && !isResponseOnItsWayLocked())
    {
        abandonProcedureLocked();
    }
    sHandler.abortTransfer();
}

void InsulinDeliveryDevice::onPhoneSecured(struct bt_conn *conn)
{
    ARG_UNUSED(conn);
    bool schedule = false;
    {
        utils::lock_guard lock(sMutex);
        if (sFeaturesPendingReconnect)
        {
            sFeatures.pending = true;
            schedule = true;
        }
    }
    if (schedule)
    {
        (void)k_work_reschedule(&sIndicationWork, K_NO_WAIT);
    }
}

void InsulinDeliveryDevice::onIddFeaturesCccChanged(uint16_t value)
{
    if ((value & BT_GATT_CCC_INDICATE) == 0U)
    {
        return;
    }
    bool schedule = false;
    {
        utils::lock_guard lock(sMutex);
        if (!sConfirmedFeatures.has_value())
        {
            const auto current = toFeaturesBytes(currentFeaturesLocked());
            sConfirmedFeatures = current;
            sFeaturesToSave = current;
            sFeaturesPendingSave = true;
            schedule = true;
        }
    }
    if (schedule)
    {
        (void)k_work_reschedule(&sIndicationWork, K_NO_WAIT);
    }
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
    IdsPacket packet{};
    {
        utils::lock_guard lock(sMutex);
        packet = currentFeaturesLocked();
    }
    return bt_gatt_attr_read(conn, attr, buf, len, offset, packet.data.data(), static_cast<uint16_t>(packet.length));
}

#ifdef CONFIG_IB_SHELL
void InsulinDeliveryDevice::onFeaturesOverride(uint32_t flags)
{
    if ((flags & ~MAX_FEATURE_FLAGS) != 0U)
    {
        LOG_WRN("Invalid IDD Features override flags: 0x%08x", static_cast<unsigned>(flags));
        return;
    }
    bool changed = false;
    {
        utils::lock_guard lock(sMutex);
        const IdsPacket before = currentFeaturesLocked();
        const IdsPacket after = IdsReadModel::featuresWithFlags(flags);
        if (!(after == before))
        {
            sFeaturesOverrideFlags = flags;
            const auto nextBytes = toFeaturesBytes(after);
            const bool differsFromConfirmed = !sConfirmedFeatures.has_value() || *sConfirmedFeatures != nextBytes;
            sFeaturesPendingReconnect = differsFromConfirmed;
            sFeatures.pending = differsFromConfirmed;
            changed = differsFromConfirmed;
        }
    }
    if (changed)
    {
        (void)k_work_reschedule(&sIndicationWork, K_NO_WAIT);
    }
}
#endif

ssize_t InsulinDeliveryDevice::onWriteIddStatusReaderControlPoint(struct bt_conn *conn, const struct bt_gatt_attr *attr,
                                                                  const void *buf, uint16_t len, uint16_t offset,
                                                                  uint8_t flags)
{
    ARG_UNUSED(flags);
    const ssize_t error = checkRequest(conn, attr, buf, len, offset);
    if (error != 0)
    {
        return error;
    }
    {
        utils::lock_guard lock(sMutex);
        if (!startProcedureLocked(conn))
        {
            return BT_GATT_ERR(BT_ATT_ERR_PROCEDURE_IN_PROGRESS);
        }
        const SystemClock clock{};
        sHandler.abortTransfer();
        const IdsPacket before = sModel.statusChanged();
        sReader.packet = sModel.handleStatusReader(static_cast<const uint8_t *>(buf), len, clock.now());
        const IdsPacket after = sModel.statusChanged();
        if (after.length != before.length || std::memcmp(after.data.data(), before.data.data(), after.length) != 0)
        {
            for (size_t i = 0U; i < sValues.size(); ++i)
            {
                if (VALUES[i].mask == IdsReadModel::STATUS_CHANGED)
                {
                    sValues[i].pending = true;
                }
            }
        }
        sReader.pending = true;
    }
    (void)k_work_reschedule(&sIndicationWork, K_NO_WAIT);
    return len;
}

ssize_t InsulinDeliveryDevice::onWriteCommandControlPoint(struct bt_conn *conn, const struct bt_gatt_attr *attr,
                                                          const void *buf, uint16_t len, uint16_t offset, uint8_t flags)
{
    ARG_UNUSED(flags);
    const ssize_t error = checkRequest(conn, attr, buf, len, offset);
    if (error != 0)
    {
        return error;
    }
    const auto *request = static_cast<const uint8_t *>(buf);
    if (IdsCommandHandler::usesCommandData(request, len) &&
        !bt_gatt_is_subscribed(conn, sCommandDataAttr, BT_GATT_CCC_NOTIFY))
    {
        return BT_GATT_ERR(BT_ATT_ERR_CCC_IMPROPER_CONF);
    }

    IdsCommandEvent event{};
    {
        utils::lock_guard lock(sMutex);
        if (IdsCommandHandler::isStop(request, len))
        {
            endExportForStopLocked(conn);
        }
        if (!startProcedureLocked(conn))
        {
            return BT_GATT_ERR(BT_ATT_ERR_PROCEDURE_IN_PROGRESS);
        }
        const SystemClock clock{};
        const IdsCommandHandler::Outcome outcome = sHandler.handle(request, len, sModel, clock.now());
        sDataNext = 0U;
        sDataEnd = outcome.dataPackets;
        sCommand.packet = outcome.response;
        sCommand.pending = outcome.response.length > 0U;
        sFlightModePendingConfirm = outcome.enterFlightMode;
        if (outcome.enterFlightMode)
        {
            const int persistErr = persistFlightMode(true);
            if (persistErr != 0)
            {
                LOG_ERR("Cannot persist flight mode (%d): refusing IDS Set Flight Mode", persistErr);
                sCommand.packet = ids_command_codec::responseCode(static_cast<uint16_t>(CommandOpCode::SET_FLIGHT_MODE),
                                                                  CommandResponse::PROCEDURE_NOT_COMPLETED);
                sFlightModePendingConfirm = false;
            }
        }
        event = outcome.event;
        if (const auto *bolus = std::get_if<BolusRequest>(&event))
        {
            sModel.expectBolus(bolus->request.number);
        }
    }
    LOG_INF("Command 0x%04x from the phone", static_cast<unsigned>(sys_get_le16(request)));
    // Without the lock: stop and cancel are answered before this returns
    std::visit(
        [](const auto &request) {
            if constexpr (!std::is_same_v<std::decay_t<decltype(request)>, std::monostate>)
            {
                sDispatcher->dispatch(request);
            }
        },
        event);
    (void)k_work_reschedule(&sIndicationWork, K_NO_WAIT);
    return len;
}

ssize_t InsulinDeliveryDevice::onWriteIddRecordAccessControlPoint(struct bt_conn *conn, const struct bt_gatt_attr *attr,
                                                                  const void *buf, uint16_t len, uint16_t offset,
                                                                  uint8_t flags)
{
    ARG_UNUSED(flags);
    const ssize_t error = checkRequest(conn, attr, buf, len, offset);
    if (error != 0)
    {
        return error;
    }
    const auto *request = static_cast<const uint8_t *>(buf);
    if (HistoryExport::usesHistoryData(request, len) &&
        !bt_gatt_is_subscribed(conn, sHistoryDataAttr, BT_GATT_CCC_NOTIFY))
    {
        return BT_GATT_ERR(BT_ATT_ERR_CCC_IMPROPER_CONF);
    }
    {
        utils::lock_guard lock(sMutex);
        const bool aborts = HistoryExport::isAbort(request, len) && sExport.isRunning() && sProcedureConn == conn;
        // An older response on its way still uses the buffer, also when a stop took over
        if (!aborts && (sRecordAccess.inFlight || !startProcedureLocked(conn)))
        {
            return BT_GATT_ERR(BT_ATT_ERR_PROCEDURE_IN_PROGRESS);
        }
        if (aborts)
        {
            ++sProcedureNumber;
            sProcedureStart = k_uptime_get();
        }
        sStopTookOver = false;
        sHandler.abortTransfer();
        sExport.start(request, len);
    }
    LOG_INF("History request 0x%02x from the phone", static_cast<unsigned>(request[0]));
    (void)k_work_reschedule(&sIndicationWork, K_NO_WAIT);
    return len;
}
