#ifndef CONTROL_SERVICE_H
#define CONTROL_SERVICE_H

#include <control/bt_ids/InsulinDeliveryDevice.h>
#include <events/EventDispatcher.h>

/**
 * @brief Service managing external insulin delivery control (BLE IDS, CTS, and BAS).
 */
class ControlService
{
public:
    /**
     * @brief Construct ControlService bound to the given event dispatcher.
     *
     * @param dispatcher Event dispatcher used for inter-service communication.
     */
    explicit ControlService(EventDispatcher &dispatcher);

    /**
     * @brief Destroy the ControlService instance.
     */
    ~ControlService();

    /**
     * @brief Initialize the underlying BLE control services and GATT handlers.
     */
    void init();

private:
    EventDispatcher &mDispatcher;
    InsulinDeliveryDevice mInsulinDeliveryDevice;
};

#endif // CONTROL_SERVICE_H
