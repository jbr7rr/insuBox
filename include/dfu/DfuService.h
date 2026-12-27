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
 * only after explicit user confirmation (`EnterUpdateModeRequest`) while no insulin delivery
 * is active (`HAZ-010`, `SW-REQ-012`). Optional bench-only `CONFIG_IB_DEBUG_USB_DFU_AUTO`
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
     * @brief Subscribe to system events and optionally enable debug auto-DFU.
     *
     * @return 0 on success, or a negative `errno` code if subscription or debug auto-enable fails.
     */
    int init();

    /**
     * @brief Enable USB-C firmware update mode if no insulin delivery is active.
     *
     * @return 0 if update mode is active, `-EBUSY` if therapy delivery is active, or a negative
     *         `errno` code if the USB transport fails to start.
     */
    int enterUpdateMode();

    /**
     * @brief Confirm the currently running MCUboot image after core boot checks succeed.
     *
     * @return 0 on success (or if already confirmed / MCUboot disabled), or a negative `errno`
     *         code if MCUboot confirmation fails.
     */
    int confirmBootImage();

    /**
     * @brief Check whether USB-C firmware update mode is currently active.
     *
     * @return True if update mode has been enabled, false otherwise.
     */
    bool isUpdateModeActive() const;

private:
    void onEnterUpdateModeRequest(const EnterUpdateModeRequest &request);
    void onPumpStatus(const PumpStatus &status);
    void onBolusProgress(const BolusProgressUpdate &update);
    void onPumpTherapySnapshot(const PumpTherapySnapshot &snapshot);

    EventDispatcher &mDispatcher;
    mutable utils::mutex mMutex;
    bool mInitialized{false};
    bool mUpdateModeActive{false};
    bool mDeliveryActive{false};
};

#endif // DFU_SERVICE_H
