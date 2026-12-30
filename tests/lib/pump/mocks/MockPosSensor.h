#ifndef MOCK_POS_SENSOR_H
#define MOCK_POS_SENSOR_H

#include <gmock/gmock.h>
#include <pump/insubox/posSensor/IPosSensor.h>

class MockPosSensor : public IPosSensor
{
public:
    MOCK_METHOD(bool, isCalibrated, (), (const, override));
    MOCK_METHOD(std::optional<float>, getPosition, (), (const, override));
    MOCK_METHOD(std::optional<PosSensorMath::PositionEstimate>, estimatePosition, (), (const, override));
    MOCK_METHOD(std::optional<PosSensorReading>, readRawValues, (), (const, override));
    MOCK_METHOD(bool, storePositionToLUT, (int position, const PosSensorReading &reading), (override));
    MOCK_METHOD(bool, beginCalibration, (), (override));
    MOCK_METHOD(LutRestoreResult, restoreSavedLUT, (), (override));
    MOCK_METHOD(bool, clearLUT, (), (override));
};

#endif // MOCK_POS_SENSOR_H
