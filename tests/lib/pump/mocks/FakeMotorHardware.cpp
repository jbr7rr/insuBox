#include "FakeMotorHardware.h"

DEFINE_FFF_GLOBALS;

FakeMotorHardware *FakeMotorHardware::sActiveInstance = nullptr;

FakeMotorHardware::FakeMotorHardware()
{
    reset();
}

FakeMotorHardware::~FakeMotorHardware()
{
    if (sActiveInstance == this)
    {
        sActiveInstance = nullptr;
    }
}

void FakeMotorHardware::reset()
{
    RESET_FAKE(fake_stepper_driver_enable);
    RESET_FAKE(fake_stepper_driver_disable);
    RESET_FAKE(fake_stepper_driver_set_micro_step_res);
    RESET_FAKE(fake_stepper_driver_get_micro_step_res);
    RESET_FAKE(fake_stepper_driver_set_event_cb);
    RESET_FAKE(fake_stepper_ctrl_move_by);
    RESET_FAKE(fake_stepper_ctrl_move_to);
    RESET_FAKE(fake_stepper_ctrl_is_moving);
    RESET_FAKE(fake_stepper_ctrl_set_microstep_interval);
    RESET_FAKE(fake_stepper_ctrl_set_reference_position);
    RESET_FAKE(fake_stepper_ctrl_get_actual_position);
    RESET_FAKE(fake_stepper_ctrl_stop);
    RESET_FAKE(fake_stepper_ctrl_set_event_cb);
    RESET_FAKE(fake_pwm_set_cycles);

    k_spinlock_key_t key = k_spin_lock(&mLock);
    mIntervalHistory.clear();
    mPwmPulseCyclesHistory.clear();
    mActualPosition = 0;
    mIsMoving = false;
    mStopCalledBeforeEventCb = false;
    mEnableTimestampMs = -1;
    mMoveTimestampMs = -1;
    mCtrlEventCb = nullptr;
    mCtrlEventUserData = nullptr;
    mDrvEventCb = nullptr;
    mDrvEventUserData = nullptr;
    k_spin_unlock(&mLock, key);

    sActiveInstance = this;

    fake_stepper_ctrl_set_event_cb_fake.custom_fake = fakeCtrlSetEventCb;
    fake_stepper_driver_set_event_cb_fake.custom_fake = fakeDrvSetEventCb;
    fake_stepper_ctrl_set_reference_position_fake.custom_fake = fakeCtrlSetRefPos;
    fake_stepper_ctrl_get_actual_position_fake.custom_fake = fakeCtrlGetActualPos;
    fake_stepper_ctrl_set_microstep_interval_fake.custom_fake = fakeCtrlSetInterval;
    fake_stepper_ctrl_is_moving_fake.custom_fake = fakeCtrlIsMoving;
    fake_stepper_driver_enable_fake.custom_fake = fakeDrvEnable;
    fake_stepper_ctrl_move_by_fake.custom_fake = fakeCtrlMoveBy;
    fake_stepper_ctrl_move_to_fake.custom_fake = fakeCtrlMoveTo;
    fake_pwm_set_cycles_fake.custom_fake = fakePwmSetCycles;
}

std::vector<uint64_t> FakeMotorHardware::getIntervalHistory()
{
    k_spinlock_key_t key = k_spin_lock(&mLock);
    auto copy = mIntervalHistory;
    k_spin_unlock(&mLock, key);
    return copy;
}

std::vector<uint32_t> FakeMotorHardware::getPwmPulseCyclesHistory()
{
    k_spinlock_key_t key = k_spin_lock(&mLock);
    auto copy = mPwmPulseCyclesHistory;
    k_spin_unlock(&mLock, key);
    return copy;
}

void FakeMotorHardware::setIsMoving(bool moving)
{
    k_spinlock_key_t key = k_spin_lock(&mLock);
    mIsMoving = moving;
    k_spin_unlock(&mLock, key);
}

void FakeMotorHardware::setActualPosition(int32_t position)
{
    k_spinlock_key_t key = k_spin_lock(&mLock);
    mActualPosition = position;
    k_spin_unlock(&mLock, key);
}

int32_t FakeMotorHardware::getActualPosition()
{
    k_spinlock_key_t key = k_spin_lock(&mLock);
    const int32_t pos = mActualPosition;
    k_spin_unlock(&mLock, key);
    return pos;
}

bool FakeMotorHardware::wasStopCalledBeforeEventCb() const
{
    return mStopCalledBeforeEventCb;
}

int64_t FakeMotorHardware::getEnableTimestampMs() const
{
    return mEnableTimestampMs;
}

int64_t FakeMotorHardware::getMoveTimestampMs() const
{
    return mMoveTimestampMs;
}

void FakeMotorHardware::triggerCtrlEvent(const struct device *dev, enum stepper_ctrl_event event) const
{
    if (mCtrlEventCb != nullptr)
    {
        mCtrlEventCb(dev, event, mCtrlEventUserData);
    }
}

void FakeMotorHardware::triggerDrvEvent(const struct device *dev, enum stepper_event event) const
{
    if (mDrvEventCb != nullptr)
    {
        mDrvEventCb(dev, event, mDrvEventUserData);
    }
}

bool FakeMotorHardware::hasCtrlEventCb() const
{
    return mCtrlEventCb != nullptr;
}

bool FakeMotorHardware::hasDrvEventCb() const
{
    return mDrvEventCb != nullptr;
}

int FakeMotorHardware::fakeCtrlSetEventCb(const struct device *dev, stepper_ctrl_event_callback_t cb, void *userData)
{
    ARG_UNUSED(dev);
    if (sActiveInstance != nullptr)
    {
        sActiveInstance->mStopCalledBeforeEventCb = (fake_stepper_ctrl_stop_fake.call_count > 0);
        sActiveInstance->mCtrlEventCb = cb;
        sActiveInstance->mCtrlEventUserData = userData;
    }
    return 0;
}

int FakeMotorHardware::fakeDrvSetEventCb(const struct device *dev, stepper_event_cb_t cb, void *userData)
{
    ARG_UNUSED(dev);
    if (sActiveInstance != nullptr)
    {
        sActiveInstance->mDrvEventCb = cb;
        sActiveInstance->mDrvEventUserData = userData;
    }
    return 0;
}

int FakeMotorHardware::fakeCtrlSetRefPos(const struct device *dev, int32_t pos)
{
    ARG_UNUSED(dev);
    if (sActiveInstance != nullptr)
    {
        sActiveInstance->setActualPosition(pos);
    }
    return 0;
}

int FakeMotorHardware::fakeCtrlGetActualPos(const struct device *dev, int32_t *pos)
{
    ARG_UNUSED(dev);
    if (sActiveInstance != nullptr && pos != nullptr)
    {
        *pos = sActiveInstance->getActualPosition();
    }
    return 0;
}

int FakeMotorHardware::fakeCtrlSetInterval(const struct device *dev, uint64_t intervalNs)
{
    ARG_UNUSED(dev);
    if (sActiveInstance != nullptr)
    {
        k_spinlock_key_t key = k_spin_lock(&sActiveInstance->mLock);
        sActiveInstance->mIntervalHistory.push_back(intervalNs);
        k_spin_unlock(&sActiveInstance->mLock, key);
    }
    return 0;
}

int FakeMotorHardware::fakeCtrlIsMoving(const struct device *dev, bool *isMoving)
{
    ARG_UNUSED(dev);
    if (sActiveInstance != nullptr && isMoving != nullptr)
    {
        k_spinlock_key_t key = k_spin_lock(&sActiveInstance->mLock);
        *isMoving = sActiveInstance->mIsMoving;
        k_spin_unlock(&sActiveInstance->mLock, key);
    }
    return 0;
}

int FakeMotorHardware::fakeDrvEnable(const struct device *dev)
{
    ARG_UNUSED(dev);
    if (sActiveInstance != nullptr)
    {
        sActiveInstance->mEnableTimestampMs = k_uptime_get();
    }
    return 0;
}

int FakeMotorHardware::fakeCtrlMoveBy(const struct device *dev, int32_t steps)
{
    ARG_UNUSED(dev);
    ARG_UNUSED(steps);
    if (sActiveInstance != nullptr)
    {
        k_spinlock_key_t key = k_spin_lock(&sActiveInstance->mLock);
        sActiveInstance->mMoveTimestampMs = k_uptime_get();
        sActiveInstance->mIsMoving = true;
        k_spin_unlock(&sActiveInstance->mLock, key);
    }
    return 0;
}

int FakeMotorHardware::fakeCtrlMoveTo(const struct device *dev, int32_t target)
{
    ARG_UNUSED(dev);
    ARG_UNUSED(target);
    if (sActiveInstance != nullptr)
    {
        k_spinlock_key_t key = k_spin_lock(&sActiveInstance->mLock);
        sActiveInstance->mMoveTimestampMs = k_uptime_get();
        sActiveInstance->mIsMoving = true;
        k_spin_unlock(&sActiveInstance->mLock, key);
    }
    return 0;
}

int FakeMotorHardware::fakePwmSetCycles(const struct device *dev, uint32_t channel, uint32_t periodCycles,
                                        uint32_t pulseCycles, pwm_flags_t flags)
{
    ARG_UNUSED(dev);
    ARG_UNUSED(channel);
    ARG_UNUSED(periodCycles);
    ARG_UNUSED(flags);
    if (sActiveInstance != nullptr)
    {
        k_spinlock_key_t key = k_spin_lock(&sActiveInstance->mLock);
        sActiveInstance->mPwmPulseCyclesHistory.push_back(pulseCycles);
        k_spin_unlock(&sActiveInstance->mLock, key);
    }
    return 0;
}
