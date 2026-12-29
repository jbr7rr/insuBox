#ifndef HMI_SERVICE_H
#define HMI_SERVICE_H

#include <ble/BleServiceMessages.h>
#include <events/EventDispatcher.h>
#include <hmi/HmiState.h>
#include <hmi/IHmiDevice.h>
#include <pump/PumpServiceMessages.h>
#include <utils/mutex.h>

/**
 * @brief Service managing display and keypad HMI interactions via `EventDispatcher`.
 */
class HmiService : public IHmiCallback
{
public:
    /**
     * @brief Construct HmiService with the Kconfig-selected HMI device.
     *
     * @param dispatcher Event dispatcher used for inter-service communication.
     */
    HmiService(EventDispatcher &dispatcher);

    /**
     * @brief Construct HmiService with an explicitly injected HMI device.
     *
     * @param dispatcher Event dispatcher used for inter-service communication.
     * @param hmiDevice Concrete or mock HMI device implementation.
     */
    HmiService(EventDispatcher &dispatcher, IHmiDevice &hmiDevice);

    /**
     * @brief Destroy the HmiService instance.
     */
    ~HmiService();

    /**
     * @brief Start the HMI work queue, subscribe to events, and schedule device initialization.
     */
    void init();

    /**
     * @brief Return a thread-safe copy of the current HMI view-model state.
     *
     * @return Latest `HmiState` snapshot.
     */
    HmiState getState() const;

    /**
     * @brief Block until pending HMI state and event work items have completed.
     */
    void flushWork();

protected:
    void userBtPairingResponse(struct bt_conn *conn, bool accepted) override;
    void btPairingModeRequest(bool enable) override;
    void bolusRequest(float amount, time_t timestamp) override;
    void stopBolusRequest() override;
    void retractRequest() override;
    void primeRequest() override;
    void tempBasalRequest(float rateUph, uint16_t durationMinutes, time_t timestamp) override;
    void cancelTempBasalRequest() override;
    void stopTherapyRequest() override;
    void resumeTherapyRequest() override;
    void basalProfileUpdateRequest(const BasalProfile &profile) override;
    void safetyLimitsUpdateRequest(const SafetyLimits &limits) override;
    void enterUpdateModeRequest() override;
    void setDateTimeRequest(time_t unixTimestamp) override;
    void setTimeZoneRequest(const TimeZoneSetting &setting) override;
    void refusePhoneTimeZoneRequest() override;
    void setConfirmPhoneTimeZoneRequest(bool confirm) override;
    void setHmiChimesMuted(bool muted) override;
    void setDisplayTimeoutSec(uint16_t timeoutSec) override;
    void clockJumpAcknowledgeRequest() override;
    void storageFaultResetRequest() override;
    void clearOcclusionFaultRequest() override;
    void clearHardwareFaultRequest() override;
    void acknowledgeAlarm(AnnunciationType type) override;
    void playChime(AudioTone tone) override;

private:
    EventDispatcher &mDispatcher;
    IHmiDevice &mHmiDevice;

    struct SimpleTask
    {
        HmiService *service;
        struct k_work work;
    };
    SimpleTask mInitTask;
    SimpleTask mBtBluetoothStateChangedTask;
    SimpleTask mBtPairingStateTask;
    SimpleTask mStateUpdateTask;
    mutable utils::mutex mStateMutex;
    HmiState mState{};
    uint32_t mLastSnapshotSequence{0U};

    struct PassKeyDisplayTask
    {
        HmiService *service;
        struct k_work work;
        struct bt_conn *conn;
        unsigned int passkey;
    };
    PassKeyDisplayTask mPassKeyDisplayTask;

    struct BolusProgressUpdateTask
    {
        HmiService *service;
        struct k_work work;
        BolusProgressUpdate update;
    };
    BolusProgressUpdateTask mBolusProgressUpdateTask;

    static k_work_q mWorkQueue;
    K_KERNEL_STACK_MEMBER(mWorkQueueBuffer, CONFIG_IB_HMI_STACK_SIZE);

    /**
     * @brief Get the hmi internal hmi device object of the selected type in Kconfig
     *
     * @param hmiCallback The hmi callback object to initialize the hmi device with
     * @return IHmiDevice&
     */
    static IHmiDevice &getHmiDevice(IHmiCallback &hmiCallback);
    void subscribeEvents();
    void initBtPairingTask();
};

#endif // HMI_SERVICE_H
