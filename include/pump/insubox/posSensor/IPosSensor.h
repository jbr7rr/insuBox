#ifndef IPOS_SENSOR_H
#define IPOS_SENSOR_H

#include <pump/insubox/posSensor/PosSensorMath.h>

#include <optional>

class IPosSensor
{
public:
    virtual ~IPosSensor() = default;

    virtual bool isCalibrated() const = 0;

    virtual std::optional<float> getPosition() const = 0;

    virtual std::optional<PosSensorReading> readRawValues() const = 0;

    virtual bool storePositionToLUT(int position, const PosSensorReading &reading) = 0;
};

#endif // IPOS_SENSOR_H
