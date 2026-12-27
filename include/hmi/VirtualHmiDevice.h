#ifndef VIRTUAL_HMI_DEVICE_H
#define VIRTUAL_HMI_DEVICE_H

#include "HmiService.h"
#include "IHmiDevice.h"

/**
 * @brief Simulated HMI device used on `native_sim` and non-display builds.
 */
class VirtualHmiDevice : public IHmiDevice
{
public:
    /**
     * @brief Construct the virtual HMI device.
     *
     * @param hmiCallback Callback interface for user-initiated HMI actions.
     */
    VirtualHmiDevice(IHmiCallback &hmiCallback);

    /**
     * @brief Destroy the VirtualHmiDevice instance.
     */
    ~VirtualHmiDevice() override;

    /**
     * @brief Initialize the virtual HMI device.
     */
    void init() override;

    /**
     * @brief Handle a Bluetooth pairing request in the virtual HMI.
     *
     * @param conn Zephyr Bluetooth connection handle.
     * @param passkey Six-digit pairing passkey to confirm.
     */
    void onUserBtPairingRequest(struct bt_conn *conn, uint32_t passkey) override;

    /**
     * @brief Handle a Bluetooth connection state change in the virtual HMI.
     *
     * @param conn Zephyr Bluetooth connection handle.
     * @param state Updated Bluetooth connection state.
     */
    void onBtBluetoothStateChanged(struct bt_conn *conn, BtState state) override;

    /**
     * @brief Log a pairing state change.
     *
     * @param pairing Latest pairing state.
     */
    void onBtPairingStateChanged(const BtPairingStateChanged &pairing) override;

    /**
     * @brief Handle a bolus progress update in the virtual HMI.
     *
     * @param update Current bolus progress snapshot.
     */
    void onBolusProgressUpdate(BolusProgressUpdate &update) override;

    /**
     * @brief Handle a refreshed HMI state snapshot in the virtual HMI.
     *
     * @param state Coherent HMI view-model snapshot.
     */
    void onStateUpdated(const HmiState &state) override;

private:
    IHmiCallback &mHmiCallback;
};

#endif // VIRTUAL_HMI_DEVICE_H
