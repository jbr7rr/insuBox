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
    /**
     * @brief Virtual destructor.
     */
    virtual ~IMotorCallback() = default;

    /**
     * @brief Notify the caller that a motor move has finished, stopped, or faulted.
     *
     * @param delivered Net insulin units moved during this command (signed).
     * @param position Updated absolute plunger position in Units.
     * @param stopped True if the move was terminated early by `Motor::stop()`.
     * @param error True if a driver fault or timer error aborted the move.
     */
    virtual void onMotorCompleted(float delivered, float position, bool stopped, bool error) = 0;
};

/**
 * @brief Stepper motor motion controller with acceleration ramping and persistent position tracking.
 */
class Motor
{
public:
    static constexpr int DRIVER_HOLD_TIME_MS = 25;

#ifdef CONFIG_IB_PUMP_INSUBOX_MOTOR_HAS_HW_BACKEND
    /**
     * @brief Construct Motor with the configured hardware stepper driver and step timer.
     *
     * @param callback Completion callback invoked after each move.
     * @param workQueue Zephyr workqueue used for settle and completion work items.
     */
    explicit Motor(IMotorCallback &callback, struct k_work_q &workQueue = k_sys_work_q);
#endif
    /**
     * @brief Construct Motor with explicitly injected stepper driver and step timer abstractions.
     *
     * @param callback Completion callback invoked after each move.
     * @param driver Stepper driver implementation.
     * @param timer Step timer implementation.
     * @param workQueue Zephyr workqueue used for settle and completion work items.
     */
    Motor(IMotorCallback &callback, IStepperDriver &driver, IStepTimer &timer,
          struct k_work_q &workQueue = k_sys_work_q);

    /**
     * @brief Destroy the Motor instance, stopping any active motion and cancelling work items.
     */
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

    /**
     * @brief Set and persist the current logical plunger position in Units.
     *
     * @param position Absolute plunger position in Units.
     * @return 0 on success, or a negative `errno` code if moving or invalid.
     */
    int setPosition(float position);

    /**
     * @brief Clear the tracked plunger position to unknown and remove the persisted value.
     */
    void clearPosition();

    /**
     * @brief Return the currently tracked plunger position in Units.
     *
     * @return Plunger position in Units, or `std::nullopt` if position is unknown.
     */
    std::optional<float> getPosition() const;

    /**
     * @brief Check whether a requested volume rounds to zero discrete motor steps for this motor's driver.
     *
     * @param units Insulin volume in Units.
     * @return True if @p units quantizes to 0 steps, false otherwise.
     */
    bool quantizesToZeroSteps(float units) const;

    /**
     * @brief Floor a positive volume to the largest driver-aligned motor step count not exceeding @p units.
     *
     * @param units Upper bound in Units.
     * @return Floored volume in Units (`<= units`, or 0.0f if @p units <= 0 or non-finite).
     */
    float floorAlignedUnits(float units) const;

    /**
     * @brief ISR entry point invoked by the step timer on each scheduled step tick.
     */
    void onStepTimerTick();

    /**
     * @brief ISR entry point invoked when the stepper driver asserts its hardware fault pin.
     */
    void onDriverFault();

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
        struct k_work_delayable work;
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
    int64_t unitsToAlignedSteps(float units) const;
    int startMove(int64_t steps, bool absolute, uint8_t speed, uint8_t powerPct);
    int wakeAndEnableDriver(bool forward, uint8_t powerPct);
    int checkFaultAndArmIrq();
    void disableDriver();
    int setVref(uint8_t powerPct);
    uint32_t computeInitialIntervalAndRamp(uint8_t speed);
    uint32_t computeNextRampInterval();
    int submitCompletionWork(k_timeout_t delay = K_NO_WAIT);
    void finishFromIsrLocked(CompletionReason reason, k_spinlock_key_t key);
    void settleTask();
    void completionTask();
    int loadCb(const char *key, size_t len, settings_read_cb readCb, void *cbArg);

#ifdef CONFIG_IB_PUMP_INSUBOX_MOTOR_HAS_HW_BACKEND
    static IStepperDriver &getDefaultDriver(Motor &motor);
    static IStepTimer &getDefaultTimer(Motor &motor);
#endif
};

#endif // MOTOR_H
