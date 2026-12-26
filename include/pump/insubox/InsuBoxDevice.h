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

class InsuBoxDevice : public IPumpDevice, public IMotorCallback
{
public:
#ifdef CONFIG_IB_PUMP_INSUBOX
    explicit InsuBoxDevice(IPumpDeviceCallback &pumpDeviceCallback);
#endif
    InsuBoxDevice(IPumpDeviceCallback &pumpDeviceCallback, IStepperDriver &driver, IStepTimer &timer,
                  IPosSensor &posSensor, struct k_work_q &workQueue = k_sys_work_q);
    ~InsuBoxDevice();

    const char *getStateName() const;
    std::optional<float> getMotorPosition() const;
    bool setEndPlayCompensationUnits(float units);
    float getEndPlayCompensationUnits() const
    {
        return mEndPlayCompUnits;
    }

#ifdef CONFIG_IB_PUMP_INSUBOX_MOTOR_SHELL
    static InsuBoxDevice *getInstance();
    int manualMotorMove(float units, bool relative, uint8_t speed, uint8_t powerPct);
    int manualMotorSetPosition(float position);
    int manualMotorClearPosition();
    void manualMotorStop();
#endif

protected:
    void init() override;

    void onBolusRequest(float amount, time_t timestamp) override;
    void onStopBolusRequest() override;
    void onRetractRequest() override;
    void onPrimeRequest() override;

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
        std::atomic<bool> completed;
        std::atomic<bool> stopRequested;
        bool takingUpEndPlay;
    } mBolusTask = {};

    struct RetractState
    {
        HomingPhase phase = HomingPhase::IDLE;
        uint16_t seekSteps = 0;
        uint16_t maxSeekSteps = 0;
        uint8_t stallCount = 0;
        uint8_t retries = 0;
        std::optional<PosSensorReading> lastReading = std::nullopt;
    } mRetractState;

    struct CalState
    {
        uint8_t flatCount = 0;
        std::optional<PosSensorReading> lastReading = std::nullopt;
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
    bool tryAcquireState(State newState);

    void bolusTask();
    void retractTask();
    void startRetract();
    void stepBottomHoming();
    void finishRetract();
    bool isCalibrationStalled(int posIndex, const PosSensorReading &reading);
    void calSensorTask();
    void primeTask();
    bool isPrimeStalled(const PosSensorReading &reading);
    void stepPrime();
    void startPrimeSettle();
    void finishPrime();
    void requestStopPrime();
    void exitPrimeToIdle(bool notifyStatus = true, bool primeSucceeded = false);
    void exitRetractOrCalToIdle(bool clearMotorPosition = false);

    void sendBolusProgressUpdate();
    void sendPumpStatusUpdate(OperationalState opState, std::optional<bool> primed = std::nullopt,
                              bool querySensor = false);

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
