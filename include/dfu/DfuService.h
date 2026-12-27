#ifndef DFU_SERVICE_H
#define DFU_SERVICE_H

#include <dfu/DfuServiceMessages.h>
#include <events/EventDispatcher.h>
#include <pump/PumpServiceMessages.h>
#include <utils/mutex.h>

/**
 * @brief Service gating on-demand USB-C firmware updates and MCUboot image self-confirmation.
 *
 * @details In clinical builds, USB-C MCUmgr transport remains disabled at boot and is enabled
 * only after explicit user confirmation (`EnterUpdateModeRequest`) once a valid pump state
 * snapshot confirms no active insulin delivery and USB-C is connected (engaging the `HAZ-010`
 * wear-interlock in `PumpService`). Optional bench-only `CONFIG_IB_DEBUG_USB_DFU_AUTO`
 * enables the transport during `init()` and is blocked from clinical builds by CI.
 */
class DfuService
{
public:
    /**
     * @brief Construct a DfuService bound to the system event dispatcher.
     *
     * @param dispatcher Event dispatcher used for update requests and pump state observation.
     */
    explicit DfuService(EventDispatcher &dispatcher);

    /**
     * @brief Subscribe to system events, request initial pump state, and optionally enable debug auto-DFU.
     *
     * @return 0 on success, or a negative `errno` code if subscription or debug auto-enable fails.
     */
    int init();

    /**
     * @brief Enable USB-C firmware update mode if pump state is known, idle, and USB-C is connected.
     *
     * @return 0 if update mode is active, `-EBUSY` if pump state is unknown, delivery is active,
     *         or USB-C wear-interlock is not engaged, or a negative `errno` code if the USB
     *         transport fails to start.
     */
    int enterUpdateMode();

    /**
     * @brief Confirm the currently running MCUboot image only if startup checks succeeded.
     *
     * @param systemHealthy True if core boot checks (`Watchdog`, `PowerService`, `DfuService`)
     *                      all succeeded; false to withhold confirmation so MCUboot can roll back.
     * @return 0 on success (or if already confirmed / MCUboot disabled), `-EPERM` if
     *         @p systemHealthy is false, or a negative `errno` code if MCUboot confirmation fails.
     */
    int confirmBootImage(bool systemHealthy);

    /**
     * @brief Check whether USB-C firmware update mode is currently active.
     *
     * @return True if update mode has been enabled, false otherwise.
     */
    bool isUpdateModeActive() const;

private:
    int enableTransport(bool enforceSafetyGate);
    void exitUpdateModeIfActive();
    void onEnterUpdateModeRequest(const EnterUpdateModeRequest &request);
    void onRetractRequest(const RetractRequest &request);
    void onPumpStatus(const PumpStatus &status);
    void onBolusProgress(const BolusProgressUpdate &update);
    void onPumpTherapySnapshot(const PumpTherapySnapshot &snapshot);
    void onUsbConnectionStateChanged(const UsbConnectionStateChanged &event);

    EventDispatcher &mDispatcher;
    mutable utils::mutex mMutex;
    bool mInitialized{false};
    bool mUpdateModeActive{false};
    bool mHasPumpState{false};
    bool mDeliveryActive{true};
    bool mUsbConnected{false};
};

#endif // DFU_SERVICE_H
