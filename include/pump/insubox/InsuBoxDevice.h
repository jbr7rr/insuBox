#ifndef INSUBOX_DEVICE_H
#define INSUBOX_DEVICE_H

#ifdef CONFIG_IB_PUMP_INSUBOX

#include <atomic>
#include <optional>
#include <pump/IPumpDevice.h>
#include <pump/PumpServiceMessages.h>
#include <pump/insubox/motor/Motor.h>
#include <pump/insubox/posSensor/PosSensor.h>
#include <zephyr/kernel.h>

class InsuBoxDevice : public IPumpDevice, public IMotorCallback
{
public:
    InsuBoxDevice(IPumpDeviceCallback &pumpDeviceCallback);
    ~InsuBoxDevice();

#ifdef CONFIG_IB_PUMP_INSUBOX_MOTOR_SHELL
    static InsuBoxDevice *getInstance();
    const char *getStateName() const;
    std::optional<float> getMotorPosition() const;
    int manualMotorDeliver(float units, uint8_t speed, uint8_t powerPct);
    int manualMotorMove(float targetUnits, uint8_t speed, uint8_t powerPct);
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

    std::atomic<State> mState = State::IDLE;
    struct SimpleTask
    {
        InsuBoxDevice *mDevice;
        k_work_delayable work;
    };
    SimpleTask mRetractTask;
    SimpleTask mCalSensorTask;
    SimpleTask mPrimeTask;
    struct BolusTask
    {
        InsuBoxDevice *device;
        k_work_delayable work;
        float requestedBolus;
        float deliveredBolus;
        time_t requestedTimestamp;
        std::atomic<bool> completed;
    } mBolusTask;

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

    struct k_work_q mWorkQueue = {};
    K_KERNEL_STACK_MEMBER(mWorkQueueBuffer, CONFIG_IB_PUMP_INSUBOX_WORKQ_STACK_SIZE);

    IPumpDeviceCallback &mPumpDeviceCallback;
    Motor &mMotor;
    PosSensor &mPosSensor;

    float mMaxPlungerDifference = 0;

    bool tryAcquireState(State newState);

    void bolusTask();
    void retractTask();
    void startRetract();
    void stepBottomHoming();
    void finishRetract();
    bool isCalibrationStalled(int posIndex, const PosSensorReading &reading);
    void calSensorTask();
    void primeTask();

    void sendBolusProgressUpdate();

    struct k_work_q &initWorkQueue();

    static Motor &createMotorInstance(IMotorCallback &callback, struct k_work_q &workQueue);
    static PosSensor &createPosSensorInstance();

#ifdef CONFIG_IB_PUMP_INSUBOX_MOTOR_SHELL
    static std::atomic<InsuBoxDevice *> sInstance;
#endif
};

#endif // CONFIG_IB_PUMP_INSUBOX
#endif // INSUBOX_DEVICE_H
