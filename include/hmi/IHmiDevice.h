#ifndef IHMI_DEVICE_H
#define IHMI_DEVICE_H

#include <ble/BLEComm.h>
#include <cstdint>
#include <hmi/HmiState.h>
#include <pump/PumpServiceMessages.h>

class IHmiCallback
{
public:
    /**
     * @brief Virtual destructor.
     */
    virtual ~IHmiCallback() = default;

    /**
     * @brief Send a response to a user Bluetooth pairing request.
     *
     * @param conn Connection object
     * @param accepted True if the user accepted the pairing request, false otherwise
     */
    virtual void userBtPairingResponse(struct bt_conn *conn, bool accepted) = 0;

    /**
     * @brief Handle the user opening or leaving the "Pair phone" page.
     *
     * @param enable True to open the pairing window, false to close it.
     */
    virtual void btPairingModeRequest(bool enable) = 0;

    /**
     * @brief Request a bolus from the pump
     *
     * @param amount Amount of insulin to be delivered
     * @param timestamp Timestamp of the request
     */
    virtual void bolusRequest(float amount, time_t timestamp) = 0;

    /**
     * @brief Request to stop the current bolus delivery
     */
    virtual void stopBolusRequest() = 0;

    /**
     * @brief Request to retract the last bolus delivery
     */
    virtual void retractRequest() = 0;

    /**
     * @brief Request to prime the pump
     */
    virtual void primeRequest() = 0;

    /**
     * @brief Request starting or replacing a temporary basal rate (TBR).
     *
     * @param rateUph Requested temporary basal rate in U/h.
     * @param durationMinutes Requested duration in minutes (1..1440).
     * @param timestamp Unix timestamp of the request.
     */
    virtual void tempBasalRequest(float rateUph, uint16_t durationMinutes, time_t timestamp) = 0;

    /**
     * @brief Request cancelling the active temporary basal rate.
     */
    virtual void cancelTempBasalRequest() = 0;

    /**
     * @brief Request saving an updated 24-hour basal schedule profile.
     *
     * @param profile Validated basal profile to persist and activate.
     */
    virtual void basalProfileUpdateRequest(const BasalProfile &profile) = 0;

    /**
     * @brief Acknowledge a latched clock jump after reviewing pump time.
     */
    virtual void clockJumpAcknowledgeRequest() = 0;

    /**
     * @brief Request an explicit storage fault lockout reset.
     */
    virtual void storageFaultResetRequest() = 0;

    /**
     * @brief Request clearing a persisted occlusion fault lockout after set inspection.
     */
    virtual void clearOcclusionFaultRequest() = 0;

    /**
     * @brief Request clearing a persisted hardware/motor fault lockout after inspection.
     */
    virtual void clearHardwareFaultRequest() = 0;

    /**
     * @brief Acknowledge or silence an active pump annunciation on the HMI and snooze Class C buzzer.
     *
     * @param type Annunciation type to acknowledge.
     */
    virtual void acknowledgeAlarm(AnnunciationType type) = 0;

    /**
     * @brief Request a non-critical HMI audio chime (preempted by Class C alarms in `PumpService`).
     *
     * @param tone Non-critical HMI tone to request.
     */
    virtual void playChime(AudioTone tone) = 0;
};

class IHmiDevice
{
public:
    /**
     * @brief Virtual destructor.
     */
    virtual ~IHmiDevice() = default;

    /**
     * @brief Initialize the HMI display and input hardware.
     */
    virtual void init() = 0;

    /**
     * @brief Handle the pairing request from the BLE stack
     *
     * @param conn Connection object
     * @param passkey Passkey to be displayed to the user
     */
    virtual void onUserBtPairingRequest(struct bt_conn *conn, uint32_t passkey) = 0;

    /**
     * @brief Handle changes in Bluetooth state
     *
     * @param conn Connection object
     * @param state New Bluetooth state
     */
    virtual void onBtBluetoothStateChanged(struct bt_conn *conn, BtState state) = 0;

    /**
     * @brief Handle progress of the pairing window or of a pairing attempt.
     *
     * @param pairing Latest pairing state.
     */
    virtual void onBtPairingStateChanged(const BtPairingStateChanged &pairing) = 0;

    /**
     * @brief Handle updates to the bolus progress
     *
     * @param update Bolus progress update containing requested and delivered amounts and timestamps
     */
    virtual void onBolusProgressUpdate(BolusProgressUpdate &update) = 0;

    /**
     * @brief Handle a refreshed HMI view-model state snapshot.
     *
     * @param state Coherent snapshot of pump, power, alarm, Bluetooth, and AID display state.
     */
    virtual void onStateUpdated(const HmiState &state) = 0;
};

#endif // IHMI_DEVICE_H
