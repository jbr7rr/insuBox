#ifndef SHELL_SERVICE_H
#define SHELL_SERVICE_H

#include <ble/BleServiceMessages.h>
#include <dfu/DfuServiceMessages.h>
#include <events/EventDispatcher.h>
#include <pump/PumpServiceMessages.h>
#include <utils/mutex.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>

#include <optional>

/**
 * @brief Debug/engineering Zephyr shell service communicating exclusively via `EventDispatcher`.
 */
class ShellService
{
public:
    /**
     * @brief Construct ShellService bound to the given event dispatcher.
     *
     * @param dispatcher Event dispatcher used to publish shell commands and receive status updates.
     */
    explicit ShellService(EventDispatcher &dispatcher);

    /**
     * @brief Destroy the ShellService instance and clear the active singleton pointer.
     */
    ~ShellService();

    /**
     * @brief Subscribe to pump and BLE events and register this instance as active.
     */
    void init();

    /**
     * @brief Return the active ShellService singleton instance.
     *
     * @return Pointer to the active ShellService, or `nullptr` if none exists.
     */
    static ShellService *getInstance();

    /**
     * @brief Handle the `insubox bolus <units>` shell command.
     *
     * @param sh Zephyr shell instance for output formatting.
     * @param argc Number of command arguments.
     * @param argv Argument string array.
     * @return 0 on success, or a negative `errno` code on invalid input.
     */
    int handleBolusCmd(const struct shell *sh, size_t argc, char **argv);

    /**
     * @brief Handle the `insubox stop` shell command.
     *
     * @param sh Zephyr shell instance for output formatting.
     * @return 0 on success, or a negative `errno` code.
     */
    int handleStopCmd(const struct shell *sh);

    /**
     * @brief Handle the `insubox retract` shell command.
     *
     * @param sh Zephyr shell instance for output formatting.
     * @return 0 on success, or a negative `errno` code.
     */
    int handleRetractCmd(const struct shell *sh);

    /**
     * @brief Handle the `insubox prime` shell command.
     *
     * @param sh Zephyr shell instance for output formatting.
     * @return 0 on success, or a negative `errno` code.
     */
    int handlePrimeCmd(const struct shell *sh);

    /**
     * @brief Handle the `insubox bt accept|reject` pairing shell command.
     *
     * @param sh Zephyr shell instance for output formatting.
     * @param accept True to accept the pending pairing request, false to reject.
     * @return 0 on success, or a negative `errno` code if no pairing request is pending.
     */
    int handleBtPairCmd(const struct shell *sh, bool accept);

    /**
     * @brief Handle the `insubox bt pair|cancel` pairing window shell commands.
     *
     * @param sh Zephyr shell instance for output formatting.
     * @param enable True to open the pairing window, false to close it.
     * @return 0 on success, or a negative `errno` code.
     */
    int handleBtPairingModeCmd(const struct shell *sh, bool enable);

    /**
     * @brief Handle the `insubox bt forget` shell command, which removes the bonded phone.
     *
     * @param sh Zephyr shell instance for output formatting.
     * @return 0 on success, or a negative `errno` code.
     */
    int handleBtForgetCmd(const struct shell *sh);

    /**
     * @brief Handle the `insubox bt status` shell command.
     *
     * @param sh Zephyr shell instance for output formatting.
     * @return 0 on success, or a negative `errno` code.
     */
    int handleBtStatusCmd(const struct shell *sh);

    /**
     * @brief Handle the `insubox bt flight <on|off|status>` shell command.
     *
     * @param sh Zephyr shell instance for output formatting.
     * @param argc Number of command arguments.
     * @param argv Argument string array.
     * @return 0 on success, or a negative `errno` code on invalid input.
     */
    int handleBtFlightCmd(const struct shell *sh, size_t argc, char **argv);

    /**
     * @brief Handle the `insubox status` shell command.
     *
     * @param sh Zephyr shell instance for output formatting.
     * @return 0 on success, or a negative `errno` code.
     */
    int handleStatusCmd(const struct shell *sh);

    /**
     * @brief Handle the `ib time` shell command.
     *
     * @param sh Zephyr shell instance for output formatting.
     * @return 0 on success, or a negative `errno` code.
     */
    int handleTimeCmd(const struct shell *sh) const;

    /**
     * @brief Handle the `insubox dispatch <event>` diagnostic shell command.
     *
     * @param sh Zephyr shell instance for output formatting.
     * @param argc Number of command arguments.
     * @param argv Argument string array.
     * @return 0 on success, or a negative `errno` code on unknown event or bad arguments.
     */
    int handleDispatchCmd(const struct shell *sh, size_t argc, char **argv);

    /**
     * @brief Dispatch an arbitrary typed event through the underlying `EventDispatcher`.
     *
     * @tparam Event Event struct type.
     * @param event Event payload to dispatch.
     */
    template <typename Event> void dispatchEvent(const Event &event)
    {
        mDispatcher.dispatch<Event>(event);
    }

private:
    struct ObservedPumpStatus
    {
        TherapyControlState therapyControlState{TherapyControlState::UNDETERMINED};
        OperationalState operationalState{OperationalState::UNDETERMINED};
        bool reservoirAttached{false};
    };

    EventDispatcher &mDispatcher;
    utils::mutex mMutex;

    struct bt_conn *mPendingPairingConn = nullptr;
    unsigned int mPendingPasskey = 0;
    bool mHasPendingPairing = false;

    std::optional<BtState> mLastBtState;
    std::optional<BtPairingStateChanged> mLastPairingState;
    bool mFlightMode{false};
    std::optional<BolusProgressUpdate> mLastBolusProgress;
    std::optional<ObservedPumpStatus> mLastPumpStatus;

    static ShellService *mInstance;

    void onPassKeyConfirmRequest(const BtPassKeyConfirmRequest &request);
    void onBtBluetoothStateChanged(const BtBluetoothStateChanged &state);
    void onBtFlightModeStateChanged(const BtFlightModeStateChanged &flightMode);
    void onBtPairingStateChanged(const BtPairingStateChanged &pairing);
    void clearPendingPairing(const struct bt_conn *conn);
    void onBolusProgressUpdate(const BolusProgressUpdate &update);
    void onPumpTherapySnapshot(const PumpTherapySnapshot &snapshot);
    static void onPumpAnnunciation(const PumpAnnunciationStatus &status);

    time_t getCurrentTimestamp() const;
};

#endif // SHELL_SERVICE_H
