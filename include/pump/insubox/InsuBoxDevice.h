#ifndef INSUBOX_DEVICE_H
#define INSUBOX_DEVICE_H

#ifdef CONFIG_IB_PUMP_INSUBOX_DEVICE

#include <atomic>
#include <optional>
#include <pump/IPumpDevice.h>
#include <pump/PumpServiceMessages.h>
#include <pump/insubox/motor/Motor.h>
#include <pump/insubox/posSensor/IPosSensor.h>
#include <zephyr/kernel.h>
#include <zephyr/settings/settings.h>

/**
 * @brief Hardware pump device coordinating stepper motor actuation and Hall plunger sensing.
 */
class InsuBoxDevice : public IPumpDevice, public IMotorCallback
{
public:
    /// Maximum tolerated motor-vs-sensor disagreement before triggering occlusion or mechanical fault.
    static constexpr float OCCLUSION_TOLERANCE_UNITS = 1.25f;

#ifdef CONFIG_IB_PUMP_INSUBOX
    /**
     * @brief Construct InsuBoxDevice with board-default stepper driver, timer, Hall sensor, and workqueue.
     *
     * @param pumpDeviceCallback Callback interface for pump status and bolus progress notifications.
     */
    explicit InsuBoxDevice(IPumpDeviceCallback &pumpDeviceCallback);
#endif
    /**
     * @brief Construct InsuBoxDevice with explicitly injected hardware abstractions (for testing or custom boards).
     *
     * @param pumpDeviceCallback Callback interface for pump status and bolus progress notifications.
     * @param driver Stepper motor driver abstraction.
     * @param timer Step pulse timer abstraction.
     * @param posSensor Hall-effect plunger position sensor abstraction.
     * @param workQueue Zephyr workqueue used to run asynchronous pump tasks.
     */
    InsuBoxDevice(IPumpDeviceCallback &pumpDeviceCallback, IStepperDriver &driver, IStepTimer &timer,
                  IPosSensor &posSensor, struct k_work_q &workQueue = k_sys_work_q);

    /**
     * @brief Destroy the InsuBoxDevice instance and cancel pending work items.
     */
    ~InsuBoxDevice();

    /**
     * @brief Return a human-readable string name for the current device state machine state.
     *
     * @return Null-terminated state name string.
     */
    const char *getStateName() const;

    /**
     * @brief Query the motor's tracked plunger position in insulin Units.
     *
     * @return Current motor position in Units, or `std::nullopt` if position is unknown.
     */
    std::optional<float> getMotorPosition() const;

    /**
     * @brief Configure the gearbox axial end-play compensation applied after plunger retraction.
     *
     * @param units End-play compensation in Units (0.0f disables compensation).
     * @return True if the value is valid and applied, false otherwise.
     */
    bool setEndPlayCompensationUnits(float units);

    /**
     * @brief Return the configured gearbox axial end-play compensation in Units.
     *
     * @return Configured end-play compensation in Units.
     */
    float getEndPlayCompensationUnits() const
    {
        return mEndPlayCompUnits;
    }

#ifdef CONFIG_IB_PUMP_INSUBOX_MOTOR_SHELL
    /**
     * @brief Return the active InsuBoxDevice singleton pointer for engineering shell commands.
     *
     * @return Pointer to the active `InsuBoxDevice`, or `nullptr` if none is registered.
     */
    static InsuBoxDevice *getInstance();

    /**
     * @brief Execute a manual engineering motor move (shell debug builds only).
     *
     * @param units Target distance (if @p relative is true) or absolute position in Units.
     * @param relative True for relative move, false for absolute position move.
     * @param speed Motor speed setting (1..100).
     * @param powerPct Motor drive power percentage (1..150).
     * @return 0 on success, or a negative `errno` code if busy or invalid.
     */
    int manualMotorMove(float units, bool relative, uint8_t speed, uint8_t powerPct);

    /**
     * @brief Override the tracked motor position (shell debug builds only).
     *
     * @param position New logical plunger position in Units.
     * @return 0 on success, or a negative `errno` code on failure.
     */
    int manualMotorSetPosition(float position);

    /**
     * @brief Clear the tracked motor position (shell debug builds only).
     *
     * @return 0 on success, or a negative `errno` code if the device is busy.
     */
    int manualMotorClearPosition();

    /**
     * @brief Stop an active manual motor move (shell debug builds only).
     */
    void manualMotorStop();
#endif

protected:
    void init() override;

    void onBolusRequest(float amount, time_t timestamp, uint32_t deliveryId) override;
    void onCancelDelivery(uint32_t deliveryId) override;
    void onStopBolusRequest() override;
    void onRetractRequest() override;
    void onPrimeRequest() override;
    void onCalibrateRequest() override;
    void playAudioTone(AudioTone tone) override;
    void stopAudioTone() override;
    MagneticCheckResult checkMagneticField() override;
    std::optional<float> readTrustedReservoirLevel() override;

    void onMotorCompleted(float delivered, float position, bool stopped, bool error) override;

    Motor &motor()
    {
        return mMotor;
    }

private:
    enum State : uint8_t
    {
        IDLE,
        DELIVERING_BOLUS,
        RETRACTING,
        PRIMING,
        CAL_SENSOR,
        MANUAL_MOTOR,
    };

    enum class HomingPhase : uint8_t
    {
        IDLE,
        FAST_RETRACT,
        SEEK_STOP,
        BACKOFF,
    };

    enum class PrimePhase : uint8_t
    {
        IDLE,
        ADVANCING,
        SETTLING,
    };

    std::atomic<State> mState = State::IDLE;
    std::atomic<bool> mRetracted = false; ///< Set by a good retract; cleared when any motion starts.
    struct SimpleTask
    {
        InsuBoxDevice *mDevice;
        k_work_delayable work;
    };
    SimpleTask mRetractTask = {};
    SimpleTask mCalSensorTask = {};
    SimpleTask mPrimeTask = {};
    struct BolusTask
    {
        InsuBoxDevice *device;
        k_work_delayable work;
        float requestedBolus;
        float deliveredBolus;
        time_t requestedTimestamp;
        uint32_t deliveryId;
        std::atomic<bool> completed;
        std::atomic<bool> stopRequested;
        bool takingUpEndPlay;
    } mBolusTask = {};
    struct k_spinlock mCancelLock = {}; ///< Keeps the next delivery from starting while one is cancelled.

    struct RetractState
    {
        HomingPhase phase = HomingPhase::IDLE;
        uint16_t seekSteps = 0;
        uint16_t maxSeekSteps = 0;
        uint8_t stallCount = 0;
        uint8_t retries = 0;
        std::optional<PosSensorReading> lastReading = std::nullopt;
    } mRetractState;
    /// Counts every Stop request, in any state. A retract or calibration is stopped when this differs from
    /// mRetractOrCalStopBase, so a Stop is never lost by a flag reset between steps or phases.
    std::atomic<uint32_t> mStopSequence = 0U;
    std::atomic<uint32_t> mRetractOrCalStopBase = 0U; ///< mStopSequence when the running motion was requested.
    std::atomic<bool> mSavedLutBlocked = false;       ///< The saved LUT could not be deleted: never restore it.

    struct CalState
    {
        uint8_t flatCount = 0;
        int16_t lastReportedPct = -1;
        std::optional<PosSensorReading> lastReading = std::nullopt;
        std::optional<CalibrationResult> pendingResult = std::nullopt; ///< Sent after the closing retract.
    } mCalState;

    struct PrimeState
    {
        PrimePhase phase = PrimePhase::IDLE;
        uint16_t stepsTaken = 0;
        uint8_t stallCount = 0;
        bool stalled = false;
        std::atomic<bool> stopRequested = false;
        std::optional<PosSensorReading> lastReading = std::nullopt;
    } mPrimeState;

    struct k_spinlock mPrimeLock = {};

    struct k_work_q &mWorkQueue;
    bool mOwnsWorkQueue = false;

    IPumpDeviceCallback &mPumpDeviceCallback;
    Motor mMotor;
    IPosSensor &mPosSensor;

    float mMaxPlungerDifference = 0;
    float mEndPlayCompUnits = 0.0f;
    float mRemainingEndPlayUnits = 0.0f;

    void armEndPlayTakeUp();
    void consumeEndPlayTakeUp(float forwardUnits);
    void persistRemainingEndPlay() const;
    int loadEndPlayCb(const char *key, size_t len, settings_read_cb readCb, void *cbArg);

    void initCommon();
    bool tryAcquireState(State newState, bool *wasRetracted = nullptr);

    void bolusTask();
    bool checkBolusPlungerHealth(float motorPos);
    void retractTask();
    void startRetract();
    void stepBottomHoming();
    bool updateHomingStallCount(const PosSensorReading &reading);
    void finishRetract();
    void beginRetract();
    bool isRetractOrCalStopRequested() const;
    void stopMotorIfRetractOrCalStopped();
    CalibrationResult invalidateLutAfter(CalibrationResult result);
    bool isCalibrationStalled(int posIndex, const PosSensorReading &reading);
    void calSensorTask();
    void resetCalState();
    void reportCalibrationProgress(int posIndex);
    void finishCalibration(CalibrationResult result);
    void primeTask();
    bool isPrimeStalled(const PosSensorReading &reading);
    void stepPrime();
    void startPrimeSettle();
    void finishPrime();
    void requestStopPrime();
    void exitPrimeToIdle(bool notifyStatus = true, bool primeSucceeded = false);
    void exitRetractOrCalToIdle(bool clearMotorPosition = false, bool retractSucceeded = false);

    void sendBolusProgressUpdate();
    void sendPumpStatusUpdate(OperationalState opState, std::optional<bool> primed = std::nullopt,
                              bool querySensor = false, std::optional<bool> retractCompleted = std::nullopt);

#ifdef CONFIG_IB_PUMP_INSUBOX
    static struct k_work_q &createWorkQueue();
    static IPosSensor &createPosSensorInstance();
#endif

#ifdef CONFIG_IB_PUMP_INSUBOX_MOTOR_SHELL
    static std::atomic<InsuBoxDevice *> sInstance;
#endif
};

#endif // CONFIG_IB_PUMP_INSUBOX_DEVICE
#endif // INSUBOX_DEVICE_H
