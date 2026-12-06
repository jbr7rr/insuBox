#ifndef SHELL_SERVICE_H
#define SHELL_SERVICE_H

#include <ble/BLEComm.h>
#include <events/EventDispatcher.h>
#include <pump/PumpServiceMessages.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>

#include <optional>

class ShellService
{
public:
    explicit ShellService(EventDispatcher &dispatcher);
    ~ShellService();

    void init();

    static ShellService *getInstance();

    int handleBolusCmd(const struct shell *sh, size_t argc, char **argv);
    int handleStopCmd(const struct shell *sh);
    int handleRetractCmd(const struct shell *sh);
    int handlePrimeCmd(const struct shell *sh);
    int handleBtPairCmd(const struct shell *sh, bool accept);
    int handleBtStatusCmd(const struct shell *sh);
    int handleStatusCmd(const struct shell *sh);
    int handleDispatchCmd(const struct shell *sh, size_t argc, char **argv);

    template <typename Event> void dispatchEvent(const Event &event)
    {
        mDispatcher.dispatch<Event>(event);
    }

private:
    EventDispatcher &mDispatcher;
    struct k_spinlock mLock = {};

    struct bt_conn *mPendingPairingConn = nullptr;
    unsigned int mPendingPasskey = 0;
    bool mHasPendingPairing = false;

    std::optional<BtState> mLastBtState;
    std::optional<BolusProgressUpdate> mLastBolusProgress;
    std::optional<PumpStatus> mLastPumpStatus;

    static ShellService *mInstance;

    void onPassKeyConfirmRequest(const BtPassKeyConfirmRequest &request);
    void onBtBluetoothStateChanged(const BtBluetoothStateChanged &state);
    void onBolusProgressUpdate(const BolusProgressUpdate &update);
    void onPumpStatusUpdate(const PumpStatus &status);

    time_t getCurrentTimestamp() const;
};

#endif // SHELL_SERVICE_H
