#ifndef INSULIN_DELIVERY_DEVICE_H
#define INSULIN_DELIVERY_DEVICE_H

#include <events/EventDispatcher.h>
#include <pump/PumpServiceMessages.h>
#include <zephyr/bluetooth/gatt.h>

class IInsulinDeliveryDevice
{
public:
    /**
     * @brief Virtual destructor.
     */
    virtual ~IInsulinDeliveryDevice() = default;

    /**
     * @brief Initialize the insulin delivery device and register its GATT service.
     *
     * @param dispatcher Event dispatcher that takes the commands from the phone. Must outlive this object.
     */
    virtual void init(EventDispatcher &dispatcher) = 0;

    /**
     * @brief Handle updates to the insulin delivery device status.
     *
     * @param status The updated status of the insulin delivery device.
     */
    virtual void onIddStatusUpdated(const PumpStatus &status) = 0;

    /**
     * @brief Handle updates to the insulin delivery device annunciation status.
     *
     * @param annunciation The type of annunciation that has been updated.
     * @param cancel If true, the annunciation is being cancelled.
     */
    virtual void onIddAnnunciationStatusUpdated(const AnnunciationType &annunciation, bool cancel = false) = 0;

    /**
     * @brief Handle a new therapy state, including basal rates and anything that blocks delivery.
     *
     * @param snapshot Therapy snapshot from the pump.
     */
    virtual void onTherapySnapshot(const PumpTherapySnapshot &snapshot) = 0;

    /**
     * @brief Handle an alarm acknowledged on the pump or by a phone.
     *
     * @param annunciation The acknowledged annunciation.
     */
    virtual void onAlarmAcknowledged(AnnunciationType annunciation) = 0;

    /**
     * @brief Handle an alarm that is silenced for a short time.
     *
     * @param annunciation The snoozed annunciation type.
     */
    virtual void onAlarmSnoozed(AnnunciationType annunciation) = 0;

    /**
     * @brief Handle the pump's answer to a request, possibly from another sender.
     *
     * @param answer The answer.
     */
    virtual void onRequestAnswer(const RequestAnswer &answer) = 0;

    /**
     * @brief Handle the progress of a bolus or basal dose.
     *
     * @param update The progress.
     */
    virtual void onBolusProgress(const BolusProgressUpdate &update) = 0;

    /**
     * @brief Pass on a part of the pump history that was asked for with `RequestHistoryPage`.
     *
     * @param page Part of the history.
     */
    virtual void onHistoryPage(const HistoryPage &page) = 0;

    /**
     * @brief Forget what a phone was doing.
     *
     * @param conn Connection that was lost.
     */
    virtual void onPhoneDisconnected(struct bt_conn *conn) = 0;
};

class IInsulinDeliveryDeviceCallback
{
public:
    /**
     * @brief Virtual destructor.
     */
    virtual ~IInsulinDeliveryDeviceCallback() = default;

    /**
     * @brief Handle GATT read of the IDD Status Changed characteristic.
     *
     * @param conn Zephyr Bluetooth connection handle.
     * @param attr GATT attribute being read.
     * @param buf Output buffer for characteristic data.
     * @param len Maximum number of bytes to read.
     * @param offset Byte offset into the attribute value.
     * @return Number of bytes read on success, or a negative `BT_GATT_ERR` code.
     */
    virtual ssize_t onReadIddStatusChanged(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
                                           uint16_t len, uint16_t offset) = 0;

    /**
     * @brief Handle GATT read of the IDD Status characteristic.
     *
     * @param conn Zephyr Bluetooth connection handle.
     * @param attr GATT attribute being read.
     * @param buf Output buffer for characteristic data.
     * @param len Maximum number of bytes to read.
     * @param offset Byte offset into the attribute value.
     * @return Number of bytes read on success, or a negative `BT_GATT_ERR` code.
     */
    virtual ssize_t onReadIddStatus(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf, uint16_t len,
                                    uint16_t offset) = 0;

    /**
     * @brief Handle GATT read of the IDD Annunciation Status characteristic.
     *
     * @param conn Zephyr Bluetooth connection handle.
     * @param attr GATT attribute being read.
     * @param buf Output buffer for characteristic data.
     * @param len Maximum number of bytes to read.
     * @param offset Byte offset into the attribute value.
     * @return Number of bytes read on success, or a negative `BT_GATT_ERR` code.
     */
    virtual ssize_t onReadIddAnnunciationStatus(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
                                                uint16_t len, uint16_t offset) = 0;

    /**
     * @brief Handle GATT read of the IDD Features characteristic.
     *
     * @param conn Zephyr Bluetooth connection handle.
     * @param attr GATT attribute being read.
     * @param buf Output buffer for characteristic data.
     * @param len Maximum number of bytes to read.
     * @param offset Byte offset into the attribute value.
     * @return Number of bytes read on success, or a negative `BT_GATT_ERR` code.
     */
    virtual ssize_t onReadIddFeatures(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf, uint16_t len,
                                      uint16_t offset) = 0;

    /**
     * @brief Handle GATT write to the IDD Status Reader Control Point characteristic.
     *
     * @param conn Zephyr Bluetooth connection handle.
     * @param attr GATT attribute being written.
     * @param buf Input buffer containing the control point request.
     * @param len Length of input data in bytes.
     * @param offset Byte offset into the attribute value.
     * @param flags GATT write flags.
     * @return Number of bytes consumed on success, or a negative `BT_GATT_ERR` code.
     */
    virtual ssize_t onWriteIddStatusReaderControlPoint(struct bt_conn *conn, const struct bt_gatt_attr *attr,
                                                       const void *buf, uint16_t len, uint16_t offset,
                                                       uint8_t flags) = 0;

    /**
     * @brief Handle GATT write to the IDD Command Control Point characteristic.
     *
     * @param conn Zephyr Bluetooth connection handle.
     * @param attr GATT attribute being written.
     * @param buf Input buffer containing the command payload.
     * @param len Length of input data in bytes.
     * @param offset Byte offset into the attribute value.
     * @param flags GATT write flags.
     * @return Number of bytes consumed on success, or a negative `BT_GATT_ERR` code.
     */
    virtual ssize_t onWriteCommandControlPoint(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf,
                                               uint16_t len, uint16_t offset, uint8_t flags) = 0;

    /**
     * @brief Handle GATT write to the IDD Record Access Control Point characteristic.
     *
     * @param conn Zephyr Bluetooth connection handle.
     * @param attr GATT attribute being written.
     * @param buf Input buffer containing the RACP request.
     * @param len Length of input data in bytes.
     * @param offset Byte offset into the attribute value.
     * @param flags GATT write flags.
     * @return Number of bytes consumed on success, or a negative `BT_GATT_ERR` code.
     */
    virtual ssize_t onWriteIddRecordAccessControlPoint(struct bt_conn *conn, const struct bt_gatt_attr *attr,
                                                       const void *buf, uint16_t len, uint16_t offset,
                                                       uint8_t flags) = 0;
};

class InsulinDeliveryDevice : public IInsulinDeliveryDevice, public IInsulinDeliveryDeviceCallback
{
public:
    /**
     * @brief Construct the BLE Insulin Delivery Service device adapter.
     */
    InsulinDeliveryDevice();

    /**
     * @brief Destroy the InsulinDeliveryDevice instance.
     */
    ~InsulinDeliveryDevice();

protected:
    void init(EventDispatcher &dispatcher) override;

    void onIddStatusUpdated(const PumpStatus &status) override;
    void onIddAnnunciationStatusUpdated(const AnnunciationType &annunciation, bool cancel = false) override;
    void onTherapySnapshot(const PumpTherapySnapshot &snapshot) override;
    void onAlarmAcknowledged(AnnunciationType annunciation) override;
    void onAlarmSnoozed(AnnunciationType annunciation) override;
    void onRequestAnswer(const RequestAnswer &answer) override;
    void onBolusProgress(const BolusProgressUpdate &update) override;
    void onHistoryPage(const HistoryPage &page) override;
    void onPhoneDisconnected(struct bt_conn *conn) override;

    ssize_t onReadIddStatusChanged(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf, uint16_t len,
                                   uint16_t offset) override;
    ssize_t onReadIddStatus(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf, uint16_t len,
                            uint16_t offset) override;
    ssize_t onReadIddAnnunciationStatus(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf, uint16_t len,
                                        uint16_t offset) override;
    ssize_t onReadIddFeatures(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf, uint16_t len,
                              uint16_t offset) override;
    ssize_t onWriteIddStatusReaderControlPoint(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf,
                                               uint16_t len, uint16_t offset, uint8_t flags) override;
    ssize_t onWriteCommandControlPoint(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf,
                                       uint16_t len, uint16_t offset, uint8_t flags) override;
    ssize_t onWriteIddRecordAccessControlPoint(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf,
                                               uint16_t len, uint16_t offset, uint8_t flags) override;
};

#endif // INSULIN_DELIVERY_DEVICE_H
