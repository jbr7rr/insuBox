#ifndef MOCK_PUMP_DEVICE_CALLBACK_H
#define MOCK_PUMP_DEVICE_CALLBACK_H

#include <gmock/gmock.h>
#include <pump/IPumpDevice.h>

class MockPumpDeviceCallback : public IPumpDeviceCallback
{
public:
    MOCK_METHOD(void, pumpStatusUpdate, (const PumpStatus &status), (override));
    MOCK_METHOD(void, bolusProgressUpdate, (const BolusProgressUpdate &update), (override));
    MOCK_METHOD(void, calibrationProgressUpdate, (const CalibrationProgressUpdate &update), (override));
    MOCK_METHOD(void, hardwareFaultDetected, (AnnunciationType fault), (override));
};

#endif // MOCK_PUMP_DEVICE_CALLBACK_H
