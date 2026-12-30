#ifndef VIRTUAL_PUMP_DEVICE_H
#define VIRTUAL_PUMP_DEVICE_H

#ifdef CONFIG_IB_PUMP_VIRTUAL

#include <pump/IPumpDevice.h>
#include <utils/mutex.h>
#include <zephyr/kernel.h>

/**
 * @brief Simulated insulin pump device used on `native_sim` and virtual builds.
 */
class VirtualPumpDevice : public IPumpDevice
{
public:
    /**
     * @brief Construct the virtual pump device.
     *
     * @param pumpDeviceCallback Callback interface receiving simulated status and progress updates.
     */
    VirtualPumpDevice(IPumpDeviceCallback &pumpDeviceCallback);

    /**
     * @brief Destroy the VirtualPumpDevice instance.
     */
    ~VirtualPumpDevice();

    /**
     * @brief Initialize the virtual pump state and work items.
     */
    void init() override;

    /**
     * @brief Start a simulated bolus delivery.
     *
     * @param amount Insulin amount to deliver in Units.
     * @param timestamp Wall-clock timestamp of the request.
     */
    void onBolusRequest(float amount, time_t timestamp, uint32_t deliveryId) override;

    void onCancelDelivery(uint32_t deliveryId) override;

    /**
     * @brief Cancel any in-progress simulated bolus delivery.
     */
    void onStopBolusRequest() override;

    /**
     * @brief Simulate retracting the plunger and detaching/unpriming the reservoir.
     */
    void onRetractRequest() override;

    /**
     * @brief Simulate priming the reservoir and transitioning the pump to primed state.
     */
    void onPrimeRequest() override;

    /**
     * @brief Simulate an explicit Hall sensor calibration sweep with progress updates.
     */
    void onCalibrateRequest() override;

    /**
     * @brief Play an audible tone on the virtual buzzer (logged on `native_sim`).
     *
     * @param tone Semantic tone to play.
     */
    void playAudioTone(AudioTone tone) override;

    /**
     * @brief Stop any active tone on the virtual buzzer.
     */
    void stopAudioTone() override;

    /**
     * @brief Return the currently active virtual buzzer tone (`AudioTone::NONE` if stopped).
     *
     * @return Active `AudioTone`.
     */
    AudioTone getActiveAudioTone() const
    {
        return mActiveAudioTone;
    }

    /**
     * @brief Return the total number of tones played on the virtual buzzer since boot.
     *
     * @return Play count.
     */
    uint32_t getAudioPlayCount() const
    {
        return mAudioPlayCount;
    }

private:
    struct SubContainer
    {
        VirtualPumpDevice *pumpDevice;
        k_work_delayable statusWork;
        float requestedBolus;
        float deliveredBolus;
        time_t requestedTimestamp;
        uint32_t deliveryId = 0U;
    };

    mutable utils::mutex mMutex;
    SubContainer mSubContainer;
    IPumpDeviceCallback &mPumpDeviceCallback;

    float mReservoirLevel = 300.0f;
    bool mPrimed = false;
    bool mRetractCompleted = false;
    bool mCalibrated = true;
    bool mCalibrating = false;
    uint8_t mCalPercent = 0U;
    AudioTone mActiveAudioTone = AudioTone::NONE;
    uint32_t mAudioPlayCount = 0U;

    void _updateStatus();
};

#endif // CONFIG_IB_VIRTUAL_PUMP
#endif // VIRTUAL_PUMP_DEVICE_H
