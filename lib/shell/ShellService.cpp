#include <control/ControlServiceMessages.h>
#include <power/PowerServiceMessages.h>
#include <shell/ShellService.h>
#include <utils/IClock.h>
#include <utils/TimeZonePlaces.h>

#include <array>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <limits>
#include <type_traits>

#define LOG_LEVEL LOG_LEVEL_DBG
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_shell_service);

ShellService *ShellService::mInstance = nullptr;

namespace
{
    constexpr size_t MAX_DISPATCH_OPT_ARGS = 10;

    bool parseField(const char *str, float &out)
    {
        if (str == nullptr || *str == '\0')
        {
            return false;
        }
        char *endPtr = nullptr;
        errno = 0;
        const float val = std::strtof(str, &endPtr);
        if (endPtr == str || *endPtr != '\0' || errno == ERANGE || !std::isfinite(val))
        {
            return false;
        }
        out = val;
        return true;
    }

    bool parseField(const char *str, bool &out)
    {
        if (str == nullptr)
        {
            return false;
        }
        if (std::strcmp(str, "1") == 0 || std::strcmp(str, "true") == 0)
        {
            out = true;
            return true;
        }
        if (std::strcmp(str, "0") == 0 || std::strcmp(str, "false") == 0)
        {
            out = false;
            return true;
        }
        return false;
    }

    template <typename T, std::enable_if_t<std::is_integral_v<T> && !std::is_same_v<T, bool>, int> = 0>
    bool parseField(const char *str, T &out)
    {
        if (str == nullptr || *str == '\0')
        {
            return false;
        }
        char *endPtr = nullptr;
        errno = 0;
        if constexpr (std::is_signed_v<T>)
        {
            const long long val = std::strtoll(str, &endPtr, 0);
            if (endPtr == str || *endPtr != '\0' || errno == ERANGE ||
                val < static_cast<long long>(std::numeric_limits<T>::min()) ||
                val > static_cast<long long>(std::numeric_limits<T>::max()))
            {
                return false;
            }
            out = static_cast<T>(val);
            return true;
        }
        else
        {
            if (str[0] == '-')
            {
                return false;
            }
            const unsigned long long val = std::strtoull(str, &endPtr, 0);
            if (endPtr == str || *endPtr != '\0' || errno == ERANGE ||
                val > static_cast<unsigned long long>(std::numeric_limits<T>::max()))
            {
                return false;
            }
            out = static_cast<T>(val);
            return true;
        }
    }

    template <typename T, std::enable_if_t<std::is_enum_v<T>, int> = 0> bool parseField(const char *str, T &out)
    {
        std::underlying_type_t<T> raw = 0;
        if (!parseField(str, raw))
        {
            return false;
        }
        out = static_cast<T>(raw);
        return true;
    }

    using EventDispatchFn = int (*)(ShellService &service, const struct shell *sh, size_t argc, char **argv);

    struct EventDescriptor
    {
        const char *name;
        const char *usage;
        EventDispatchFn dispatch;
    };

    template <typename Event, auto... MemberPtrs>
    int dispatchEventFields(ShellService &service, const struct shell *sh, size_t argc, char **argv)
    {
        if (sh == nullptr || (argc > 0 && argv == nullptr))
        {
            LOG_ERR("Invalid event dispatch arguments");
            return -EINVAL;
        }

        constexpr size_t EXPECTED_ARGS = sizeof...(MemberPtrs);
        if (argc != EXPECTED_ARGS)
        {
            shell_error(sh, "Expected %zu argument(s), got %zu", EXPECTED_ARGS, argc);
            return -EINVAL;
        }

        Event event{};
        if constexpr (EXPECTED_ARGS > 0)
        {
            size_t argIndex = 0;
            bool ok = true;
            ((ok = ok && parseField(argv[argIndex++], event.*MemberPtrs)), ...);
            if (!ok)
            {
                shell_error(sh, "Invalid value for argument %zu: '%s'", argIndex, argv[argIndex - 1]);
                return -EINVAL;
            }
        }

        service.dispatchEvent<Event>(event);
        return 0;
    }

    template <typename Event, auto... MemberPtrs>
    constexpr EventDescriptor makeEvent(const char *name, const char *usage)
    {
        return {name, usage, &dispatchEventFields<Event, MemberPtrs...>};
    }

    int dispatchBtPairResponse(ShellService &service, const struct shell *sh, size_t argc, char **argv)
    {
        if (sh == nullptr || (argc > 0 && argv == nullptr))
        {
            LOG_ERR("Invalid BT pair response arguments");
            return -EINVAL;
        }

        if (argc != 1)
        {
            shell_error(sh, "Expected 1 argument (<accept:0|1>), got %zu", argc);
            return -EINVAL;
        }

        bool accept = false;
        if (!parseField(argv[0], accept))
        {
            shell_error(sh, "Invalid value for accept: '%s' (expected 0|1|true|false)", argv[0]);
            return -EINVAL;
        }
        return service.handleBtPairCmd(sh, accept);
    }

    int dispatchSetTimeZone(ShellService &service, const struct shell *sh, size_t argc, char **argv)
    {
        if (sh == nullptr || (argc > 0 && argv == nullptr))
        {
            LOG_ERR("Invalid time zone arguments");
            return -EINVAL;
        }
        if (argc != 1)
        {
            shell_error(sh, "Expected 1 argument (<place|minutes from UTC>), got %zu", argc);
            return -EINVAL;
        }
        TimeZoneSetting setting{};
        for (size_t i = 0U; i < TIME_ZONE_PLACES.size(); ++i)
        {
            if (std::strcmp(argv[0], TIME_ZONE_PLACES[i].name) == 0)
            {
                setting.source = TimeZoneSource::PLACE;
                setting.placeIndex = static_cast<uint8_t>(i);
            }
        }
        if (setting.source == TimeZoneSource::NOT_SET && parseField(argv[0], setting.offsets.standardOffsetMinutes))
        {
            setting.source = TimeZoneSource::OTHER;
        }
        if (!setting.isValid())
        {
            shell_error(sh, "Unknown time zone: '%s'", argv[0]);
            return -EINVAL;
        }
        service.dispatchEvent(SetTimeZone{setting});
        return 0;
    }

    constexpr EventDescriptor EVENT_TABLE[] = {
        makeEvent<StopBolus>("StopBolus", ""),
        makeEvent<RetractRequest>("RetractRequest", ""),
        makeEvent<PrimeRequest>("PrimeRequest", ""),
        makeEvent<ClockJumpAcknowledge>("ClockJumpAcknowledge", ""),
        makeEvent<SetClock, &SetClock::time>("SetClock", "<unix timestamp>"),
        makeEvent<StorageFaultReset>("StorageFaultReset", ""),
        makeEvent<EnterUpdateModeRequest>("EnterUpdateModeRequest", ""),
        makeEvent<ClearOcclusionFault>("ClearOcclusionFault", ""),
        makeEvent<ClearHardwareFault>("ClearHardwareFault", ""),
        makeEvent<ClearMagneticFault>("ClearMagneticFault", ""),
        makeEvent<AlarmAcknowledge, &AlarmAcknowledge::annunciation>("AlarmAcknowledge", "<annunciation:u16>"),
        makeEvent<PumpFaultEvent, &PumpFaultEvent::fault>("PumpFaultEvent", "<fault:u16>"),
        makeEvent<UsbConnectionStateChanged, &UsbConnectionStateChanged::connected>("UsbConnectionStateChanged",
                                                                                    "<connected:0|1>"),
        makeEvent<BolusRequest, &BolusRequest::amount, &BolusRequest::timestamp>("BolusRequest",
                                                                                 "<amount:float> <timestamp:int>"),
        makeEvent<TempBasalRequest, &TempBasalRequest::rateUph, &TempBasalRequest::durationMinutes,
                  &TempBasalRequest::timestamp>("TempBasalRequest", "<rate:float> <minutes:u16> <timestamp:int>"),
        makeEvent<CancelTempBasal>("CancelTempBasal", ""),
        makeEvent<CancelBolus, &CancelBolus::bolusId>("CancelBolus", "<bolus id:u16>"),
        makeEvent<StopTherapy>("StopTherapy", ""),
        makeEvent<ResumeTherapy>("ResumeTherapy", ""),
        makeEvent<BolusProgressUpdate, &BolusProgressUpdate::requestedAmount, &BolusProgressUpdate::requestedTimestamp,
                  &BolusProgressUpdate::deliveredAmount, &BolusProgressUpdate::deliveredTimestamp,
                  &BolusProgressUpdate::completed>(
            "BolusProgressUpdate", "<req:float> <reqTs:int> <deliv:float> <delivTs:int> <completed:0|1>"),
        makeEvent<BatteryStatus, &BatteryStatus::socPercent, &BatteryStatus::batteryValid>("BatteryStatus",
                                                                                           "<soc:u8> <valid:0|1>"),
        makeEvent<PumpAnnunciationStatus, &PumpAnnunciationStatus::annunciation, &PumpAnnunciationStatus::cancel>(
            "PumpAnnunciationStatus", "<annunciation:u16> <cancel:0|1>"),
        {"SetTimeZone", "<place, e.g. Europe/Amsterdam|minutes from UTC>", &dispatchSetTimeZone},
        makeEvent<RefusePhoneTimeZone>("RefusePhoneTimeZone", ""),
        makeEvent<SetConfirmPhoneTimeZone, &SetConfirmPhoneTimeZone::confirm>("SetConfirmPhoneTimeZone",
                                                                              "<confirm:0|1>"),
        makeEvent<SetIddFeaturesOverride, &SetIddFeaturesOverride::flags>("SetIddFeaturesOverride", "<flags:u32>"),
        makeEvent<ClearActiveBasalTemplate>("ClearActiveBasalTemplate", ""),
        {"BtPassKeyConfirmResponse", "<accept:0|1>", &dispatchBtPairResponse},
    };

    void getDynamicEventCmd(size_t idx, struct shell_static_entry *entry)
    {
        if (idx < std::size(EVENT_TABLE))
        {
            entry->syntax = EVENT_TABLE[idx].name;
            entry->handler = NULL;
            entry->subcmd = NULL;
            entry->help = EVENT_TABLE[idx].usage;
        }
        else
        {
            entry->syntax = NULL;
        }
    }

    SHELL_DYNAMIC_CMD_CREATE(subDispatchEvents, getDynamicEventCmd);

    int getActiveService(const struct shell *sh, ShellService **outService)
    {
        if (sh == nullptr || outService == nullptr)
        {
            LOG_ERR("Invalid active service lookup arguments");
            return -EINVAL;
        }

        ShellService *service = ShellService::getInstance();
        if (service == nullptr)
        {
            shell_error(sh, "ShellService is not initialized");
            return -ENODEV;
        }
        *outService = service;
        return 0;
    }

    int cmdBolus(const struct shell *sh, size_t argc, char **argv)
    {
        ShellService *service = nullptr;
        int err = getActiveService(sh, &service);
        if (err != 0)
        {
            return err;
        }
        return service->handleBolusCmd(sh, argc, argv);
    }

    int cmdStop(const struct shell *sh, size_t argc, char **argv)
    {
        ARG_UNUSED(argc);
        ARG_UNUSED(argv);

        ShellService *service = nullptr;
        int err = getActiveService(sh, &service);
        if (err != 0)
        {
            return err;
        }
        return service->handleStopCmd(sh);
    }

    int cmdRetract(const struct shell *sh, size_t argc, char **argv)
    {
        ARG_UNUSED(argc);
        ARG_UNUSED(argv);

        ShellService *service = nullptr;
        int err = getActiveService(sh, &service);
        if (err != 0)
        {
            return err;
        }
        return service->handleRetractCmd(sh);
    }

    int cmdPrime(const struct shell *sh, size_t argc, char **argv)
    {
        ARG_UNUSED(argc);
        ARG_UNUSED(argv);

        ShellService *service = nullptr;
        int err = getActiveService(sh, &service);
        if (err != 0)
        {
            return err;
        }
        return service->handlePrimeCmd(sh);
    }

    int cmdBtAccept(const struct shell *sh, size_t argc, char **argv)
    {
        ARG_UNUSED(argc);
        ARG_UNUSED(argv);

        ShellService *service = nullptr;
        int err = getActiveService(sh, &service);
        if (err != 0)
        {
            return err;
        }
        return service->handleBtPairCmd(sh, true);
    }

    int cmdBtReject(const struct shell *sh, size_t argc, char **argv)
    {
        ARG_UNUSED(argc);
        ARG_UNUSED(argv);

        ShellService *service = nullptr;
        int err = getActiveService(sh, &service);
        if (err != 0)
        {
            return err;
        }
        return service->handleBtPairCmd(sh, false);
    }

    int cmdBtPair(const struct shell *sh, size_t argc, char **argv)
    {
        ARG_UNUSED(argc);
        ARG_UNUSED(argv);

        ShellService *service = nullptr;
        int err = getActiveService(sh, &service);
        if (err != 0)
        {
            return err;
        }
        return service->handleBtPairingModeCmd(sh, true);
    }

    int cmdBtCancel(const struct shell *sh, size_t argc, char **argv)
    {
        ARG_UNUSED(argc);
        ARG_UNUSED(argv);

        ShellService *service = nullptr;
        int err = getActiveService(sh, &service);
        if (err != 0)
        {
            return err;
        }
        return service->handleBtPairingModeCmd(sh, false);
    }

    int cmdBtForget(const struct shell *sh, size_t argc, char **argv)
    {
        ARG_UNUSED(argc);
        ARG_UNUSED(argv);

        ShellService *service = nullptr;
        int err = getActiveService(sh, &service);
        if (err != 0)
        {
            return err;
        }
        return service->handleBtForgetCmd(sh);
    }

    int cmdBtStatus(const struct shell *sh, size_t argc, char **argv)
    {
        ARG_UNUSED(argc);
        ARG_UNUSED(argv);

        ShellService *service = nullptr;
        int err = getActiveService(sh, &service);
        if (err != 0)
        {
            return err;
        }
        return service->handleBtStatusCmd(sh);
    }

    int cmdBtFlight(const struct shell *sh, size_t argc, char **argv)
    {
        ShellService *service = nullptr;
        int err = getActiveService(sh, &service);
        if (err != 0)
        {
            return err;
        }
        return service->handleBtFlightCmd(sh, argc, argv);
    }

    int cmdStatus(const struct shell *sh, size_t argc, char **argv)
    {
        ARG_UNUSED(argc);
        ARG_UNUSED(argv);

        ShellService *service = nullptr;
        int err = getActiveService(sh, &service);
        if (err != 0)
        {
            return err;
        }
        return service->handleStatusCmd(sh);
    }

    int cmdTime(const struct shell *sh, size_t argc, char **argv)
    {
        ARG_UNUSED(argc);
        ARG_UNUSED(argv);

        ShellService *service = nullptr;
        int err = getActiveService(sh, &service);
        if (err != 0)
        {
            return err;
        }
        return service->handleTimeCmd(sh);
    }

    int cmdDispatch(const struct shell *sh, size_t argc, char **argv)
    {
        ShellService *service = nullptr;
        int err = getActiveService(sh, &service);
        if (err != 0)
        {
            return err;
        }
        return service->handleDispatchCmd(sh, argc, argv);
    }

    SHELL_STATIC_SUBCMD_SET_CREATE(
        subBtCmds, SHELL_CMD_ARG(accept, NULL, "Accept pending BT pairing request", cmdBtAccept, 1, 0),
        SHELL_CMD_ARG(reject, NULL, "Reject pending BT pairing request", cmdBtReject, 1, 0),
        SHELL_CMD_ARG(pair, NULL, "Open the phone pairing window", cmdBtPair, 1, 0),
        SHELL_CMD_ARG(cancel, NULL, "Close the phone pairing window", cmdBtCancel, 1, 0),
        SHELL_CMD_ARG(forget, NULL, "Remove the paired phone", cmdBtForget, 1, 0),
        SHELL_CMD_ARG(status, NULL, "Show BT connection and pairing status", cmdBtStatus, 1, 0),
        SHELL_CMD_ARG(flight, NULL, "Flight mode: ib bt flight <on|off|status>", cmdBtFlight, 2, 0),
        SHELL_SUBCMD_SET_END);

    SHELL_STATIC_SUBCMD_SET_CREATE(
        subIbCmds, SHELL_CMD_ARG(bolus, NULL, "Request bolus delivery: ib bolus <units>", cmdBolus, 2, 0),
        SHELL_CMD_ARG(stop, NULL, "Stop active bolus or prime operation", cmdStop, 1, 0),
        SHELL_CMD_ARG(retract, NULL, "Retract pump plunger", cmdRetract, 1, 0),
        SHELL_CMD_ARG(prime, NULL, "Prime pump plunger", cmdPrime, 1, 0),
        SHELL_CMD(bt, &subBtCmds, "Bluetooth pairing commands", NULL),
        SHELL_CMD_ARG(status, NULL, "Show latest observed event status", cmdStatus, 1, 0),
        SHELL_CMD_ARG(time, NULL, "Show current wall-clock time in seconds", cmdTime, 1, 0),
        SHELL_CMD_ARG(dispatch, &subDispatchEvents, "Dispatch event: ib dispatch <EventName> [args...]", cmdDispatch, 1,
                      MAX_DISPATCH_OPT_ARGS),
        SHELL_SUBCMD_SET_END);

    SHELL_CMD_REGISTER(ib, &subIbCmds, "InsuBox event shell commands", NULL);
} // namespace

ShellService::ShellService(EventDispatcher &dispatcher) : mDispatcher(dispatcher)
{
    LOG_DBG("ShellService constructor");
    mInstance = this;

    const bool subPasskey = mDispatcher.subscribe<BtPassKeyConfirmRequest>(
        [this](const BtPassKeyConfirmRequest &request) { onPassKeyConfirmRequest(request); });
    const bool subBtState = mDispatcher.subscribe<BtBluetoothStateChanged>(
        [this](const BtBluetoothStateChanged &state) { onBtBluetoothStateChanged(state); });
    const bool subPairing = mDispatcher.subscribe<BtPairingStateChanged>(
        [this](const BtPairingStateChanged &pairing) { onBtPairingStateChanged(pairing); });
    const bool subFlight = mDispatcher.subscribe<BtFlightModeStateChanged>(
        [this](const BtFlightModeStateChanged &flightMode) { onBtFlightModeStateChanged(flightMode); });
    const bool subBolusProgress = mDispatcher.subscribe<BolusProgressUpdate>(
        [this](const BolusProgressUpdate &update) { onBolusProgressUpdate(update); });
    const bool subPumpSnapshot = mDispatcher.subscribe<PumpTherapySnapshot>(
        [this](const PumpTherapySnapshot &snapshot) { onPumpTherapySnapshot(snapshot); });
    const bool subAnnunciation = mDispatcher.subscribe<PumpAnnunciationStatus>(onPumpAnnunciation);

    if (!subPasskey || !subBtState || !subPairing || !subFlight)
    {
        LOG_ERR("Failed to subscribe ShellService to BT events");
    }
    if (!subBolusProgress || !subPumpSnapshot || !subAnnunciation)
    {
        LOG_ERR("Failed to subscribe ShellService to pump events");
    }
}

ShellService::~ShellService()
{
    if (mInstance == this)
    {
        mInstance = nullptr;
    }
}

void ShellService::init()
{
    LOG_INF("Initializing ShellService (use 'ib --help' for commands)");
    mDispatcher.dispatch<BtFlightModeStatusRequest>({});
}

ShellService *ShellService::getInstance()
{
    return mInstance;
}

int ShellService::handleBolusCmd(const struct shell *sh, size_t argc, char **argv)
{
    if (sh == nullptr || argv == nullptr)
    {
        LOG_ERR("Invalid bolus command arguments");
        return -EINVAL;
    }

    if (argc < 2 || argv[1] == nullptr)
    {
        shell_error(sh, "Usage: ib bolus <units>");
        return -EINVAL;
    }

    float amount = 0.0f;
    if (!parseField(argv[1], amount) || amount <= 0.0f)
    {
        shell_error(sh, "Invalid bolus amount '%s' (expected positive number)", argv[1]);
        return -EINVAL;
    }

    const time_t timestamp = getCurrentTimestamp();
    mDispatcher.dispatch<BolusRequest>({amount, timestamp});
    shell_print(sh, "Dispatched BolusRequest: amount=%.2f U, timestamp=%lld", static_cast<double>(amount),
                static_cast<long long>(timestamp));
    return 0;
}

int ShellService::handleStopCmd(const struct shell *sh)
{
    if (sh == nullptr || mInstance != this)
    {
        LOG_ERR("Invalid stop command context");
        return -EINVAL;
    }

    mDispatcher.dispatch<StopBolus>({});
    shell_print(sh, "Dispatched StopBolus");
    return 0;
}

int ShellService::handleRetractCmd(const struct shell *sh)
{
    if (sh == nullptr || mInstance != this)
    {
        LOG_ERR("Invalid retract command context");
        return -EINVAL;
    }

    mDispatcher.dispatch<RetractRequest>({});
    shell_print(sh, "Dispatched RetractRequest");
    return 0;
}

int ShellService::handlePrimeCmd(const struct shell *sh)
{
    if (sh == nullptr || mInstance != this)
    {
        LOG_ERR("Invalid prime command context");
        return -EINVAL;
    }

    mDispatcher.dispatch<PrimeRequest>({});
    shell_print(sh, "Dispatched PrimeRequest");
    return 0;
}

int ShellService::handleBtPairCmd(const struct shell *sh, bool accept)
{
    if (sh == nullptr || mInstance != this)
    {
        LOG_ERR("Invalid BT pair command context");
        return -EINVAL;
    }

    struct bt_conn *conn = nullptr;
    unsigned int passkey = 0;
    bool hasPending = false;

    {
        utils::lock_guard<utils::mutex> lock(mMutex);
        if (mHasPendingPairing)
        {
            conn = mPendingPairingConn;
            passkey = mPendingPasskey;
            hasPending = true;
            mPendingPairingConn = nullptr;
            mPendingPasskey = 0;
            mHasPendingPairing = false;
        }
    }

    if (!hasPending)
    {
        shell_error(sh, "No pending BT pairing request");
        return -ENOENT;
    }

    mDispatcher.dispatch<BtPassKeyConfirmResponse>({conn, accept});
    shell_print(sh, "Dispatched BtPassKeyConfirmResponse: passkey=%06u, accept=%s", passkey, accept ? "true" : "false");
    return 0;
}

int ShellService::handleBtPairingModeCmd(const struct shell *sh, bool enable)
{
    if (sh == nullptr || mInstance != this)
    {
        LOG_ERR("Invalid BT pairing mode command context");
        return -EINVAL;
    }

    mDispatcher.dispatch<BtPairingModeRequest>({enable});
    shell_print(sh, "Dispatched BtPairingModeRequest: enable=%s", enable ? "true" : "false");
    return 0;
}

int ShellService::handleBtForgetCmd(const struct shell *sh)
{
    if (sh == nullptr || mInstance != this)
    {
        LOG_ERR("Invalid BT forget command context");
        return -EINVAL;
    }

    mDispatcher.dispatch<BtForgetPhoneRequest>({});
    shell_print(sh, "Dispatched BtForgetPhoneRequest");
    return 0;
}

int ShellService::handleBtStatusCmd(const struct shell *sh)
{
    if (sh == nullptr || mInstance != this)
    {
        LOG_ERR("Invalid BT status command context");
        return -EINVAL;
    }

    std::optional<BtState> btState;
    std::optional<BtPairingStateChanged> pairing;
    bool hasPending = false;
    unsigned int passkey = 0;
    bool flightMode = false;
    {
        utils::lock_guard<utils::mutex> lock(mMutex);
        btState = mLastBtState;
        pairing = mLastPairingState;
        hasPending = mHasPendingPairing;
        passkey = mPendingPasskey;
        flightMode = mFlightMode;
    }

    const char *stateStr = "unknown";
    if (btState.has_value())
    {
        stateStr = (btState.value() == BtState::BT_STATE_CONNECTED) ? "connected" : "disconnected";
    }

    shell_print(sh, "BT state: %s", stateStr);
    shell_print(sh, "Flight mode: %s", flightMode ? "on" : "off");
    const bool windowOpen = pairing.has_value() && pairing->remainingSec > 0U;
    shell_print(sh, "Pairing window: %s", windowOpen ? "open" : "closed");
    if (hasPending)
    {
        shell_print(sh, "Pending pairing passkey: %06u (use 'ib bt accept' or 'ib bt reject')", passkey);
    }
    else
    {
        shell_print(sh, "Pending pairing: none");
    }
    return 0;
}

int ShellService::handleBtFlightCmd(const struct shell *sh, size_t argc, char **argv)
{
    if (sh == nullptr || mInstance != this)
    {
        LOG_ERR("Invalid BT flight command context");
        return -EINVAL;
    }
    if (argc < 2U || argv == nullptr || argv[1] == nullptr)
    {
        shell_error(sh, "Usage: ib bt flight <on|off|status>");
        return -EINVAL;
    }

    if (strcmp(argv[1], "status") == 0)
    {
        bool flightMode = false;
        {
            utils::lock_guard<utils::mutex> lock(mMutex);
            flightMode = mFlightMode;
        }
        shell_print(sh, "Flight mode: %s", flightMode ? "on" : "off");
        return 0;
    }
    if (strcmp(argv[1], "on") == 0)
    {
        mDispatcher.dispatch<BtFlightModeRequest>({true, false});
        shell_print(sh, "Dispatched BtFlightModeRequest: enable=true");
        return 0;
    }
    if (strcmp(argv[1], "off") == 0)
    {
        mDispatcher.dispatch<BtFlightModeRequest>({false, false});
        shell_print(sh, "Dispatched BtFlightModeRequest: enable=false");
        return 0;
    }

    shell_error(sh, "Usage: ib bt flight <on|off|status>");
    return -EINVAL;
}

int ShellService::handleStatusCmd(const struct shell *sh)
{
    if (sh == nullptr || mInstance != this)
    {
        LOG_ERR("Invalid status command context");
        return -EINVAL;
    }

    std::optional<BolusProgressUpdate> bolusProgress;
    std::optional<ObservedPumpStatus> pumpStatus;
    {
        utils::lock_guard<utils::mutex> lock(mMutex);
        bolusProgress = mLastBolusProgress;
        pumpStatus = mLastPumpStatus;
    }

    if (bolusProgress.has_value())
    {
        const auto &bp = bolusProgress.value();
        shell_print(sh, "Last bolus: delivered=%.2f / %.2f U, completed=%s", static_cast<double>(bp.deliveredAmount),
                    static_cast<double>(bp.requestedAmount), bp.completed ? "true" : "false");
    }
    else
    {
        shell_print(sh, "Last bolus: none");
    }

    if (pumpStatus.has_value())
    {
        const auto &ps = pumpStatus.value();
        shell_print(sh, "Pump status: therapy=%d, operational=%d, reservoirAttached=%d",
                    static_cast<int>(ps.therapyControlState), static_cast<int>(ps.operationalState),
                    ps.reservoirAttached ? 1 : 0);
    }
    else
    {
        shell_print(sh, "Pump status: none");
    }

#ifdef CONFIG_IB_PUMP_VIRTUAL
    shell_print(sh, "Pump backend: virtual");
#else
    shell_print(sh, "Pump backend: hardware");
#endif

    return handleBtStatusCmd(sh);
}

int ShellService::handleTimeCmd(const struct shell *sh) const
{
    if (sh == nullptr || mInstance != this)
    {
        LOG_ERR("Invalid time command context");
        return -EINVAL;
    }

    const time_t now = SystemClock{}.now();
    shell_print(sh, "Time: %lld", static_cast<long long>(now));
    return 0;
}

int ShellService::handleDispatchCmd(const struct shell *sh, size_t argc, char **argv)
{
    if (sh == nullptr || argv == nullptr)
    {
        LOG_ERR("Invalid dispatch command arguments");
        return -EINVAL;
    }

    if (argc < 2 || argv[1] == nullptr)
    {
        shell_print(sh, "Available events (usage: ib dispatch <EventName> [args...]):");
        for (const auto &entry : EVENT_TABLE)
        {
            shell_print(sh, "  %-26s %s", entry.name, entry.usage);
        }
        return 0;
    }

    for (const auto &entry : EVENT_TABLE)
    {
        if (std::strcmp(argv[1], entry.name) == 0)
        {
            const int err = entry.dispatch(*this, sh, argc - 2, argv + 2);
            if (err == 0)
            {
                shell_print(sh, "Dispatched %s", entry.name);
            }
            return err;
        }
    }

    shell_error(sh, "Unknown event '%s' (run 'ib dispatch' to list events)", argv[1]);
    return -ENOENT;
}

void ShellService::onBtFlightModeStateChanged(const BtFlightModeStateChanged &flightMode)
{
    utils::lock_guard<utils::mutex> lock(mMutex);
    mFlightMode = flightMode.enabled;
}

void ShellService::onPassKeyConfirmRequest(const BtPassKeyConfirmRequest &request)
{
    {
        utils::lock_guard<utils::mutex> lock(mMutex);
        mPendingPairingConn = request.conn;
        mPendingPasskey = request.passkey;
        mHasPendingPairing = true;
    }

    LOG_INF("BT pairing request: passkey=%06u (run 'ib bt accept' or 'ib bt reject')", request.passkey);
}

void ShellService::onBtBluetoothStateChanged(const BtBluetoothStateChanged &state)
{
    utils::lock_guard<utils::mutex> lock(mMutex);
    mLastBtState = state.state;
    if (state.state == BtState::BT_STATE_DISCONNECTED)
    {
        clearPendingPairing(state.conn);
    }
}

void ShellService::clearPendingPairing(const struct bt_conn *conn)
{
    if (mHasPendingPairing && mPendingPairingConn == conn)
    {
        mPendingPairingConn = nullptr;
        mPendingPasskey = 0;
        mHasPendingPairing = false;
    }
}

void ShellService::onBtPairingStateChanged(const BtPairingStateChanged &pairing)
{
    constexpr std::array<const char *, 4> STATE_NAMES = {"closed", "open", "succeeded", "failed"};
    const auto index = static_cast<size_t>(pairing.state);
    if (index >= STATE_NAMES.size())
    {
        LOG_ERR("Unknown pairing state %u", static_cast<unsigned>(index));
        return;
    }

    {
        utils::lock_guard<utils::mutex> lock(mMutex);
        mLastPairingState = pairing;
        if (pairing.state == BtPairingState::SUCCEEDED || pairing.state == BtPairingState::FAILED)
        {
            clearPendingPairing(pairing.conn);
        }
    }

    LOG_INF("BT pairing %s, window %u s, bonded=%d", STATE_NAMES[index], pairing.remainingSec, pairing.hasBondedPhone);
}

void ShellService::onBolusProgressUpdate(const BolusProgressUpdate &update)
{
    utils::lock_guard<utils::mutex> lock(mMutex);
    mLastBolusProgress = update;
}

void ShellService::onPumpTherapySnapshot(const PumpTherapySnapshot &snapshot)
{
    utils::lock_guard<utils::mutex> lock(mMutex);
    mLastPumpStatus =
        ObservedPumpStatus{snapshot.therapyControlState, snapshot.operationalState, snapshot.reservoirAttached};
}

void ShellService::onPumpAnnunciation(const PumpAnnunciationStatus &status)
{
    LOG_INF("Annunciation 0x%04x %s", static_cast<unsigned>(status.annunciation), status.cancel ? "cleared" : "raised");
}

time_t ShellService::getCurrentTimestamp() const
{
#ifdef CONFIG_POSIX_TIMERS
    struct timespec currentTime = {};
    if (sys_clock_gettime(SYS_CLOCK_REALTIME, &currentTime) == 0)
    {
        return currentTime.tv_sec;
    }
#endif
    return static_cast<time_t>(k_uptime_seconds());
}
