#ifndef DFU_SERVICE_MESSAGES_H
#define DFU_SERVICE_MESSAGES_H

/**
 * @brief Request to enter USB-C firmware update mode (dispatched after explicit HMI confirmation).
 */
struct EnterUpdateModeRequest
{
};

/**
 * @brief Status notification published when USB-C firmware update mode changes or is rejected.
 */
struct UpdateModeStatusEvent
{
    bool active{false};
    bool rejected{false};
};

#endif // DFU_SERVICE_MESSAGES_H
