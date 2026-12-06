#ifndef MOCK_MOTOR_CALLBACK_H
#define MOCK_MOTOR_CALLBACK_H

#include <gmock/gmock.h>
#include <pump/insubox/motor/Motor.h>

class MockMotorCallback : public IMotorCallback
{
public:
    MOCK_METHOD(void, onMotorCompleted, (float delivered, float position, bool stopped, bool error), (override));
};

#endif // MOCK_MOTOR_CALLBACK_H
