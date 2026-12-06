#ifndef FAKE_MOTOR_HARDWARE_H
#define FAKE_MOTOR_HARDWARE_H

#include <zephyr/drivers/pwm/pwm_fake.h>
#include <zephyr/fff.h>
#include <zephyr/kernel.h>

#include <cstdint>
#include <vector>

#include "stepper_fake.h"

class FakeMotorHardware
{
public:
    FakeMotorHardware();
    ~FakeMotorHardware();

    void reset();

    std::vector<uint64_t> getIntervalHistory();
    std::vector<uint32_t> getPwmPulseCyclesHistory();

    void setIsMoving(bool moving);
    void setActualPosition(int32_t position);
    int32_t getActualPosition();

    bool wasStopCalledBeforeEventCb() const;
    int64_t getEnableTimestampMs() const;
    int64_t getMoveTimestampMs() const;

    void triggerCtrlEvent(const struct device *dev, enum stepper_ctrl_event event) const;
    void triggerDrvEvent(const struct device *dev, enum stepper_event event) const;
    bool hasCtrlEventCb() const;
    bool hasDrvEventCb() const;

private:
    struct k_spinlock mLock = {};
    std::vector<uint64_t> mIntervalHistory;
    std::vector<uint32_t> mPwmPulseCyclesHistory;
    int32_t mActualPosition = 0;
    bool mIsMoving = false;
    bool mStopCalledBeforeEventCb = false;
    int64_t mEnableTimestampMs = -1;
    int64_t mMoveTimestampMs = -1;
    stepper_ctrl_event_callback_t mCtrlEventCb = nullptr;
    void *mCtrlEventUserData = nullptr;
    stepper_event_cb_t mDrvEventCb = nullptr;
    void *mDrvEventUserData = nullptr;

    static FakeMotorHardware *sActiveInstance;

    static int fakeCtrlSetEventCb(const struct device *dev, stepper_ctrl_event_callback_t cb, void *userData);
    static int fakeDrvSetEventCb(const struct device *dev, stepper_event_cb_t cb, void *userData);
    static int fakeCtrlSetRefPos(const struct device *dev, int32_t pos);
    static int fakeCtrlGetActualPos(const struct device *dev, int32_t *pos);
    static int fakeCtrlSetInterval(const struct device *dev, uint64_t intervalNs);
    static int fakeCtrlIsMoving(const struct device *dev, bool *isMoving);
    static int fakeDrvEnable(const struct device *dev);
    static int fakeCtrlMoveBy(const struct device *dev, int32_t steps);
    static int fakeCtrlMoveTo(const struct device *dev, int32_t target);
    static int fakePwmSetCycles(const struct device *dev, uint32_t channel, uint32_t periodCycles, uint32_t pulseCycles,
                                pwm_flags_t flags);
};

#endif // FAKE_MOTOR_HARDWARE_H
