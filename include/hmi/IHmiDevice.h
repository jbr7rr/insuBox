#ifndef IHMI_DEVICE_H
#define IHMI_DEVICE_H

#include <ble/BleServiceMessages.h>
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
     * @brief Request entering or leaving BLE flight mode (radio off) from the pump HMI.
     *
     * @param enable True to turn BLE off, false to re-enable BLE.
     */
    virtual void setFlightModeRequest(bool enable)
    {
        (void)enable;
    }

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
     * @brief Request an explicit Hall position sensor calibration sweep.
     */
    virtual void calibrateRequest() {}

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
     * @brief Stop all insulin until the user resumes.
     */
    virtual void stopTherapyRequest() = 0;

    /**
     * @brief Allow insulin again after `stopTherapyRequest()`.
     */
    virtual void resumeTherapyRequest() = 0;

    /**
     * @brief Request saving an updated 24-hour basal schedule profile.
     *
     * @param profile Validated basal profile to persist and activate.
     * @param templateNumber Template captured when the editor opened, or 0 for the current active template.
     * @param expectedRevision Template revision captured when the editor opened, or 0 for no revision check.
     */
    virtual void basalProfileUpdateRequest(const BasalProfile &profile, uint8_t templateNumber = 0U,
                                           uint32_t expectedRevision = 0U) = 0;

    /**
     * @brief Request reading one basal profile template from the pump.
     *
     * @param templateNumber 1-based template slot (`1..BasalProfileTemplates::COUNT`).
     */
    virtual void basalTemplateReadRequest(uint8_t templateNumber)
    {
        (void)templateNumber;
    }

    /**
     * @brief Request activating one configured basal profile template.
     *
     * @param templateNumber 1-based template slot (`1..BasalProfileTemplates::COUNT`).
     * @param expectedRevision Template revision captured when the action was presented, or 0 for no revision check.
     */
    virtual void basalTemplateActivateRequest(uint8_t templateNumber, uint32_t expectedRevision = 0U)
    {
        (void)templateNumber;
        (void)expectedRevision;
    }

    /**
     * @brief Request resetting one configured, non-active basal profile template.
     *
     * @param templateNumber 1-based template slot (`1..BasalProfileTemplates::COUNT`).
     * @param expectedRevision Template revision captured when the action was presented, or 0 for no revision check.
     */
    virtual void basalTemplateResetRequest(uint8_t templateNumber, uint32_t expectedRevision = 0U)
    {
        (void)templateNumber;
        (void)expectedRevision;
    }

    /**
     * @brief Request updating persisted patient-type and therapy safety limits.
     *
     * @param limits Validated safety limits configuration to persist and enforce.
     */
    virtual void safetyLimitsUpdateRequest(const SafetyLimits &limits) = 0;

    /**
     * @brief Request entering USB-C firmware update mode after explicit HMI confirmation.
     */
    virtual void enterUpdateModeRequest() = 0;

    /**
     * @brief Manually set the pump wall clock (UTC seconds) as a fallback after battery replacement.
     *
     * @param unixTimestamp Target UTC Unix timestamp in seconds.
     */
    virtual void setDateTimeRequest(time_t unixTimestamp) = 0;

    /**
     * @brief Set the time zone the user chose. Also answers a waiting time zone from the phone.
     *
     * @param setting Chosen time zone.
     */
    virtual void setTimeZoneRequest(const TimeZoneSetting &setting) = 0;

    /**
     * @brief Keep the pump's time zone instead of the phone's.
     */
    virtual void refusePhoneTimeZoneRequest() = 0;

    /**
     * @brief Choose whether a new time zone from the phone has to be confirmed on the pump.
     *
     * @param confirm True to ask the user, false to use it at once.
     */
    virtual void setConfirmPhoneTimeZoneRequest(bool confirm) = 0;

    /**
     * @brief Mute or unmute non-critical HMI chimes (Class C critical alarms always sound).
     *
     * @param muted True to mute non-critical HMI chimes, false to enable them.
     */
    virtual void setHmiChimesMuted(bool muted) = 0;

    /**
     * @brief Update the display inactivity sleep timeout in seconds.
     *
     * @param timeoutSec Desired timeout in seconds (clamped to valid bounds).
     */
    virtual void setDisplayTimeoutSec(uint16_t timeoutSec) = 0;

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
     * @brief Request clearing a persisted magnetic fault lockout after moving away from magnetic interference.
     */
    virtual void clearMagneticFaultRequest() = 0;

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
     * @brief Handle a refreshed HMI view-model state snapshot.
     *
     * @param state Coherent snapshot of pump, power, alarm, Bluetooth, and AID display state.
     */
    virtual void onStateUpdated(const HmiState &state) = 0;

    /**
     * @brief Handle a basal profile template loaded from the pump in response to `basalTemplateReadRequest()`.
     *
     * @param view Loaded template view (profile, template number, revision, and status).
     */
    virtual void onBasalTemplateView(const BasalTemplateView &view)
    {
        (void)view;
    }
};

#endif // IHMI_DEVICE_H
