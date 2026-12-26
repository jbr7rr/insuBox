#ifndef CONTROL_SERVICE_H
#define CONTROL_SERVICE_H

#include <control/bt_ids/InsulinDeliveryDevice.h>
#include <events/EventDispatcher.h>

/**
 * @brief Service managing external insulin delivery control (e.g. BLE IDS).
 */
class ControlService
{
public:
    /**
     * @brief Construct ControlService with the Kconfig-selected insulin delivery device.
     *
     * @param dispatcher Event dispatcher used for inter-service communication.
     */
    ControlService(EventDispatcher &dispatcher);

    /**
     * @brief Construct ControlService with an explicitly injected insulin delivery device.
     *
     * @param dispatcher Event dispatcher used for inter-service communication.
     * @param insulinDeliveryDevice Concrete or mock insulin delivery device implementation.
     */
    ControlService(EventDispatcher &dispatcher, IInsulinDeliveryDevice &insulinDeliveryDevice);

    /**
     * @brief Destroy the ControlService instance.
     */
    ~ControlService();

    /**
     * @brief Initialize the underlying insulin delivery device and subscribe to events.
     */
    void init();

private:
    EventDispatcher &mDispatcher;
    IInsulinDeliveryDevice &mInsulinDeliveryDevice;

    static IInsulinDeliveryDevice &getInsulinDeliveryDevice();
};

#endif // CONTROL_SERVICE_H