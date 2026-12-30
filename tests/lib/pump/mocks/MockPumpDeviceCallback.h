#ifndef MOCK_PUMP_DEVICE_CALLBACK_H
#define MOCK_PUMP_DEVICE_CALLBACK_H

#include <gmock/gmock.h>
#include <pump/IPumpDevice.h>

class MockPumpDeviceCallback : public IPumpDeviceCallback
{
public:
    MOCK_METHOD(void, pumpStatusUpdate, (const PumpStatus &status), (override));
    MOCK_METHOD(void, bolusProgressUpdate, (const BolusProgressUpdate &update), (override));
    MOCK_METHOD(void, hardwareFaultDetected, (AnnunciationType fault), (override));
    MOCK_METHOD(void, calibrationProgress, (uint8_t percent), (override));
    MOCK_METHOD(void, calibrationFinished, (CalibrationResult result), (override));
};

#endif // MOCK_PUMP_DEVICE_CALLBACK_H
