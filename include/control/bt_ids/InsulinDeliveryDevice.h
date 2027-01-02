#ifndef INSULIN_DELIVERY_DEVICE_H
#define INSULIN_DELIVERY_DEVICE_H

#include <events/EventDispatcher.h>
#include <pump/PumpServiceMessages.h>
#include <zephyr/bluetooth/gatt.h>

/**
 * @brief BLE Insulin Delivery Service (IDS) device adapter bridging GATT callbacks and `EventDispatcher`.
 */
class InsulinDeliveryDevice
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

    /**
     * @brief Initialize the insulin delivery device and register its GATT service.
     *
     * @param dispatcher Event dispatcher that takes the commands from the phone. Must outlive this object.
     */
    void init(EventDispatcher &dispatcher);

    /**
     * @brief Handle a new therapy state, including basal rates, annunciations, and anything that blocks delivery.
     *
     * @param snapshot Therapy snapshot from the pump.
     */
    void onTherapySnapshot(const PumpTherapySnapshot &snapshot);

    /**
     * @brief Handle the pump's answer to a request, possibly from another sender.
     *
     * @param answer The answer.
     */
    void onRequestAnswer(const RequestAnswer &answer);

    /**
     * @brief Send the data and response for a matching basal template read.
     * @param view Pump reply with the requested template or a rejection.
     */
    void onBasalTemplateView(const BasalTemplateView &view);

    /**
     * @brief Handle the progress of a bolus or basal dose.
     *
     * @param update The progress.
     */
    void onBolusProgress(const BolusProgressUpdate &update);

    /**
     * @brief Pass on a part of the pump history that was asked for with `RequestHistoryPage`.
     *
     * @param page Part of the history.
     */
    void onHistoryPage(const HistoryPage &page);

    /**
     * @brief Forget what a phone was doing.
     *
     * @param conn Connection that was lost.
     */
    void onPhoneDisconnected(struct bt_conn *conn);

    /**
     * @brief Handle an encrypted/authenticated phone connection becoming ready.
     *
     * @details Schedules any pending IDD Features indication (IDS 1.0.1 §3.5.1).
     *
     * @param conn Secured connection handle.
     */
    void onPhoneSecured(struct bt_conn *conn);

    /**
     * @brief Handle changes to the IDD Features CCCD.
     *
     * @param value New CCCD bitmask.
     */
    void onIddFeaturesCccChanged(uint16_t value);

#ifdef CONFIG_IB_SHELL
    /**
     * @brief Override the 24-bit IDD Features flags for conformance testing and indicate changes.
     *
     * @param flags 24-bit feature flags value.
     */
    void onFeaturesOverride(uint32_t flags);
#endif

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
    ssize_t onReadIddStatusChanged(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf, uint16_t len,
                                   uint16_t offset);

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
    ssize_t onReadIddStatus(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf, uint16_t len,
                            uint16_t offset);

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
    ssize_t onReadIddAnnunciationStatus(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf, uint16_t len,
                                        uint16_t offset);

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
    ssize_t onReadIddFeatures(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf, uint16_t len,
                              uint16_t offset);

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
    ssize_t onWriteIddStatusReaderControlPoint(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf,
                                               uint16_t len, uint16_t offset, uint8_t flags);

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
    ssize_t onWriteCommandControlPoint(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf,
                                       uint16_t len, uint16_t offset, uint8_t flags);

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
    ssize_t onWriteIddRecordAccessControlPoint(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf,
                                               uint16_t len, uint16_t offset, uint8_t flags);
};

#endif // INSULIN_DELIVERY_DEVICE_H
