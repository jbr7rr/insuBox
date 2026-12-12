#ifndef MOTOR_H
#define MOTOR_H

#include <pump/insubox/motor/IStepTimer.h>
#include <pump/insubox/motor/IStepperDriver.h>
#include <zephyr/kernel.h>
#include <zephyr/settings/settings.h>

#include <cstdint>
#include <optional>

class IMotorCallback
{
public:
    virtual ~IMotorCallback() = default;
    virtual void onMotorCompleted(float delivered, float position, bool stopped, bool error) = 0;
};

class Motor : public IStepperDriverCallback, public IStepTimerCallback
{
public:
#ifdef CONFIG_IB_PUMP_INSUBOX_MOTOR_DRV8428
    explicit Motor(IMotorCallback &callback, struct k_work_q &workQueue = k_sys_work_q);
#endif
    Motor(IMotorCallback &callback, IStepperDriver &driver, IStepTimer &timer,
          struct k_work_q &workQueue = k_sys_work_q);
    ~Motor();

    /**
     * @brief Deliver the specified number of units, from the current position.
     *
     * @param units The number of units to move.
     * @param speed The speed of the motor. 1 - 100. (1 is slowest possible, 100 is fastest).
     * @param powerPct The power percentage to use for the motor. 1 - 150.
     *
     * @return int 0 on success, negative error code on failure.
     */
    int deliver(float units, uint8_t speed = 10, uint8_t powerPct = 100);

    /**
     * @brief Move the motor to the specified position.
     *
     * @details This will move the motor to the specified position. Counting from the retracted position,
     * 0 means plunger completely retracted.
     *
     * @param units The position to move to, in units. Can be negative in order to correct the position if it is
     * incorrect.
     * @param speed The speed of the motor. 1 - 100. (1 is slowest possible, 100 is fastest).
     * @param powerPct The power percentage to use for the motor. 1 - 150. (100 is nominal, 150 is overdrive).
     *
     * @return int 0 on success, negative error code on failure.
     */
    int moveToPosition(float units, uint8_t speed = 100, uint8_t powerPct = 100);

    /**
     * @brief Stop the motor immediately.
     */
    void stop();

    int setPosition(float position);
    void clearPosition();
    std::optional<float> getPosition() const;

protected:
    void onStepTimerTick() override;
    void onDriverFault() override;

private:
    enum class MotionState : uint8_t
    {
        Idle,
        Starting,
        Moving,
        Completing,
    };

    enum class CompletionReason : uint8_t
    {
        None,
        Completed,
        NoOp,
        Stopped,
        Fault,
        TimerError,
    };

    struct SettleWork
    {
        Motor *motor;
        struct k_work_delayable work;
    };

    struct CompletionWork
    {
        Motor *motor;
        struct k_work work;
    };

    IMotorCallback &mCallback;
    IStepperDriver &mDriver;
    IStepTimer &mTimer;
    struct k_work_q &mWorkQueue;
    mutable struct k_spinlock mLock = {};

    std::optional<float> mCurrentPosition = std::nullopt;
    MotionState mState = MotionState::Idle;
    CompletionReason mReason = CompletionReason::None;
    int32_t mActualSteps = 0;
    int32_t mPreMoveSteps = 0;
    uint32_t mRemainingSteps = 0;
    int8_t mStepDir = 1;
    bool mDriverEnergized = false;

    uint32_t mFirstIntervalNs = 0;
    uint32_t mTargetIntervalNs = 0;
    uint32_t mRampStartFreqMHz = 0;
    uint32_t mRampTargetFreqMHz = 0;
    uint32_t mRampTotalSteps = 0;
    uint32_t mRampStepIndex = 0;

    SettleWork mSettleWork = {};
    CompletionWork mCompletionWork = {};

    void initWorkItems();
    int reserveMove(int32_t deltaSteps, uint8_t speed, uint8_t powerPct);
    int startMoveSteps(int32_t deltaSteps, uint8_t speed, uint8_t powerPct);
    int wakeAndEnableDriver(bool forward, uint8_t powerPct);
    int checkFaultAndArmIrq();
    void disableDriver();
    int setVref(uint8_t powerPct);
    uint32_t computeInitialIntervalAndRamp(uint8_t speed);
    uint32_t computeNextRampInterval();
    void settleTask();
    void completionTask();

    int loadCb(const char *key, size_t len, settings_read_cb readCb, void *cbArg, void *param);

#ifdef CONFIG_IB_PUMP_INSUBOX_MOTOR_DRV8428
    static IStepperDriver &getDefaultDriver(IStepperDriverCallback &callback);
    static IStepTimer &getDefaultTimer(IStepTimerCallback &callback);
#endif
};

#endif // MOTOR_H
