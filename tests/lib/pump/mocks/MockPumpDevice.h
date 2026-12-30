#ifndef MOCK_PUMP_DEVICE_H
#define MOCK_PUMP_DEVICE_H

#include <gmock/gmock.h>
#include <pump/IPumpDevice.h>

class MockPumpDevice : public IPumpDevice
{
public:
    MOCK_METHOD(void, init, (), (override));
    MOCK_METHOD(void, onBolusRequest, (float amount, time_t timestamp, uint32_t deliveryId), (override));
    MOCK_METHOD(void, onCancelDelivery, (uint32_t deliveryId), (override));
    MOCK_METHOD(void, onStopBolusRequest, (), (override));
    MOCK_METHOD(void, onRetractRequest, (), (override));
    MOCK_METHOD(void, onPrimeRequest, (), (override));
    MOCK_METHOD(void, onCalibrateRequest, (), (override));
    MOCK_METHOD(void, playAudioTone, (AudioTone tone), (override));
    MOCK_METHOD(void, stopAudioTone, (), (override));
    MOCK_METHOD(MagneticCheckResult, checkMagneticField, (), (override));
    MOCK_METHOD(std::optional<float>, readTrustedReservoirLevel, (), (override));
};

#endif // MOCK_PUMP_DEVICE_H
