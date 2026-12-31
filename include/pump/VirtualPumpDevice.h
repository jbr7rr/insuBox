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
     * @brief Configurable step timings for simulated prime, retract, and calibration operations.
     *
     * Defaults provide realistic interactive durations on `native_sim` (~5 s prime, 2–8 s retract
     * proportional to plunger travel, ~10 s calibration in 5% steps). Unit tests can pass shorter
     * intervals so test suites stay fast.
     */
    struct TimingConfig
    {
        uint32_t primeStepMs = 250U;     ///< Delay per prime step (20 steps = 5.0 s).
        uint32_t primeSteps = 20U;       ///< Number of prime steps (10 U / 20 = 0.5 U per step).
        uint32_t retractTickMs = 250U;   ///< Delay per retract step.
        uint32_t retractMinMs = 2000U;   ///< Minimum retract duration when near home (ms).
        uint32_t retractMaxMs = 8000U;   ///< Full-stroke retract duration from empty (ms).
        uint32_t calibrateTickMs = 500U; ///< Delay per calibration step (20 steps of 5% = 10.0 s).
        uint8_t calibrateStepPct = 5U;   ///< Calibration percentage increment per step.
    };

    /**
     * @brief Construct the virtual pump device with realistic default simulator timings.
     *
     * @param pumpDeviceCallback Callback interface receiving simulated status and progress updates.
     */
    explicit VirtualPumpDevice(IPumpDeviceCallback &pumpDeviceCallback);

    /**
     * @brief Construct the virtual pump device with custom step timings.
     *
     * @param pumpDeviceCallback Callback interface receiving simulated status and progress updates.
     * @param timing Step-timing configuration for simulated prime, retract, and calibration.
     */
    VirtualPumpDevice(IPumpDeviceCallback &pumpDeviceCallback, TimingConfig timing);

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
    enum class ActiveOp : uint8_t
    {
        NONE = 0U,
        PRIMING,
        RETRACTING,
        CALIBRATING,
    };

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
    TimingConfig mTiming;

    float mReservoirLevel = 300.0f;
    bool mPrimed = false;
    bool mRetractCompleted = false;
    bool mCalibrated = true;
    ActiveOp mActiveOp = ActiveOp::NONE;
    uint32_t mOpStep = 0U;
    uint32_t mOpTotalSteps = 0U;
    float mOpStartReservoir = 300.0f;
    uint8_t mCalPercent = 0U;
    AudioTone mActiveAudioTone = AudioTone::NONE;
    uint32_t mAudioPlayCount = 0U;

    uint32_t computeRetractStepsLocked() const;
    void advancePrimeLocked(uint32_t &nextDelayMs);
    void advanceRetractLocked(uint32_t &nextDelayMs);
    void advanceCalibrateLocked(uint32_t &nextDelayMs, bool &hasCalProgress, CalibrationProgressUpdate &calProgress);
    void advanceBolusLocked(uint32_t &nextDelayMs, bool &hasProgress, BolusProgressUpdate &progress);
    void _updateStatus();
};

#endif // CONFIG_IB_VIRTUAL_PUMP
#endif // VIRTUAL_PUMP_DEVICE_H
