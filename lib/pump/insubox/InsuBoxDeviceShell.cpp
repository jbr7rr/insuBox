#include <pump/insubox/InsuBoxDevice.h>
#include <zephyr/shell/shell.h>

#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdlib>

#define LOG_LEVEL LOG_LEVEL_INF
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_motor_shell);

namespace
{
    constexpr uint8_t DEFAULT_DELIVER_SPEED = 10U;
    constexpr uint8_t DEFAULT_MOVE_SPEED = 100U;
    constexpr uint8_t DEFAULT_POWER_PCT = 100U;
    constexpr uint8_t MIN_SPEED = 1U;
    constexpr uint8_t MAX_SPEED = 100U;
    constexpr uint8_t MIN_POWER_PCT = 1U;
    constexpr uint8_t MAX_POWER_PCT = 150U;

    bool parseFloatArg(const char *str, float &out)
    {
        if (str == nullptr || *str == '\0')
        {
            return false;
        }

        char *endPtr = nullptr;
        errno = 0;
        const float value = std::strtof(str, &endPtr);
        if (endPtr == str || *endPtr != '\0' || errno == ERANGE || !std::isfinite(value))
        {
            return false;
        }

        out = value;
        return true;
    }

    bool parseUint8Range(const char *str, uint8_t minVal, uint8_t maxVal, uint8_t &out)
    {
        if (str == nullptr || *str == '\0' || str[0] == '-')
        {
            return false;
        }

        char *endPtr = nullptr;
        errno = 0;
        const unsigned long value = std::strtoul(str, &endPtr, 10);
        if (endPtr == str || *endPtr != '\0' || errno == ERANGE || value < minVal || value > maxVal)
        {
            return false;
        }

        out = static_cast<uint8_t>(value);
        return true;
    }

    int getActiveDevice(const struct shell *sh, InsuBoxDevice *&outDevice)
    {
        if (sh == nullptr)
        {
            LOG_ERR("Shell handle is null");
            return -EINVAL;
        }

        InsuBoxDevice *device = InsuBoxDevice::getInstance();
        if (device == nullptr)
        {
            shell_error(sh, "InsuBoxDevice is not initialized");
            return -ENODEV;
        }

        outDevice = device;
        return 0;
    }

    int parseOptionalSpeedAndPower(const struct shell *sh, size_t argc, char **argv, uint8_t &speed, uint8_t &powerPct)
    {
        if (sh == nullptr || argv == nullptr)
        {
            LOG_ERR("Invalid optional parameter arguments");
            return -EINVAL;
        }

        if (argc >= 3 && !parseUint8Range(argv[2], MIN_SPEED, MAX_SPEED, speed))
        {
            shell_error(sh, "Invalid speed '%s' (expected %u..%u)", argv[2], MIN_SPEED, MAX_SPEED);
            return -EINVAL;
        }

        if (argc >= 4 && !parseUint8Range(argv[3], MIN_POWER_PCT, MAX_POWER_PCT, powerPct))
        {
            shell_error(sh, "Invalid power '%s' (expected %u..%u)", argv[3], MIN_POWER_PCT, MAX_POWER_PCT);
            return -EINVAL;
        }

        return 0;
    }

    int cmdMotorStatus(const struct shell *sh, size_t argc, char **argv)
    {
        ARG_UNUSED(argc);
        ARG_UNUSED(argv);

        InsuBoxDevice *device = nullptr;
        const int devErr = getActiveDevice(sh, device);
        if (devErr != 0)
        {
            return devErr;
        }

        const char *stateName = device->getStateName();
        if (stateName == nullptr)
        {
            shell_error(sh, "Unknown pump state");
            return -EIO;
        }

        const auto pos = device->getMotorPosition();
        if (pos.has_value())
        {
            shell_print(sh, "Pump state: %s, motor position: %.4f U", stateName, static_cast<double>(pos.value()));
        }
        else
        {
            shell_print(sh, "Pump state: %s, motor position: unset", stateName);
        }
        return 0;
    }

    int cmdMotorSetPos(const struct shell *sh, size_t argc, char **argv)
    {
        InsuBoxDevice *device = nullptr;
        const int devErr = getActiveDevice(sh, device);
        if (devErr != 0)
        {
            return devErr;
        }

        float position = 0.0f;
        if (argc < 2 || argv == nullptr || !parseFloatArg(argv[1], position))
        {
            shell_error(sh, "Usage: motor setpos <units>");
            return -EINVAL;
        }

        const int err = device->manualMotorSetPosition(position);
        if (err != 0)
        {
            shell_error(sh, "Failed to set motor position: %d (state=%s)", err, device->getStateName());
            return err;
        }

        const auto aligned = device->getMotorPosition();
        shell_print(sh, "Motor position set to %.4f U", static_cast<double>(aligned.value_or(position)));
        return 0;
    }

    int cmdMotorClearPos(const struct shell *sh, size_t argc, char **argv)
    {
        ARG_UNUSED(argc);
        ARG_UNUSED(argv);

        InsuBoxDevice *device = nullptr;
        const int devErr = getActiveDevice(sh, device);
        if (devErr != 0)
        {
            return devErr;
        }

        const int err = device->manualMotorClearPosition();
        if (err != 0)
        {
            shell_error(sh, "Failed to clear motor position: %d (state=%s)", err, device->getStateName());
            return err;
        }

        shell_print(sh, "Motor position cleared");
        return 0;
    }

    int cmdMotorDeliver(const struct shell *sh, size_t argc, char **argv)
    {
        InsuBoxDevice *device = nullptr;
        const int devErr = getActiveDevice(sh, device);
        if (devErr != 0)
        {
            return devErr;
        }

        float units = 0.0f;
        if (argc < 2 || argv == nullptr || !parseFloatArg(argv[1], units) || units <= 0.0f)
        {
            shell_error(sh, "Usage: motor deliver <units> [speed:1..100] [power:1..150]");
            return -EINVAL;
        }

        uint8_t speed = DEFAULT_DELIVER_SPEED;
        uint8_t powerPct = DEFAULT_POWER_PCT;
        const int optErr = parseOptionalSpeedAndPower(sh, argc, argv, speed, powerPct);
        if (optErr != 0)
        {
            return optErr;
        }

        const int err = device->manualMotorDeliver(units, speed, powerPct);
        if (err != 0)
        {
            shell_error(sh, "Failed to deliver %.2f U: %d (state=%s)", static_cast<double>(units), err,
                        device->getStateName());
            return err;
        }

        shell_print(sh, "Started motor deliver: %.2f U (speed=%u, power=%u%%)", static_cast<double>(units), speed,
                    powerPct);
        return 0;
    }

    int cmdMotorMove(const struct shell *sh, size_t argc, char **argv)
    {
        InsuBoxDevice *device = nullptr;
        const int devErr = getActiveDevice(sh, device);
        if (devErr != 0)
        {
            return devErr;
        }

        float targetUnits = 0.0f;
        if (argc < 2 || argv == nullptr || !parseFloatArg(argv[1], targetUnits))
        {
            shell_error(sh, "Usage: motor move <target_units> [speed:1..100] [power:1..150]");
            return -EINVAL;
        }

        uint8_t speed = DEFAULT_MOVE_SPEED;
        uint8_t powerPct = DEFAULT_POWER_PCT;
        const int optErr = parseOptionalSpeedAndPower(sh, argc, argv, speed, powerPct);
        if (optErr != 0)
        {
            return optErr;
        }

        const int err = device->manualMotorMove(targetUnits, speed, powerPct);
        if (err != 0)
        {
            shell_error(sh, "Failed to move to %.2f U: %d (state=%s)", static_cast<double>(targetUnits), err,
                        device->getStateName());
            return err;
        }

        shell_print(sh, "Started motor move to %.2f U (speed=%u, power=%u%%)", static_cast<double>(targetUnits), speed,
                    powerPct);
        return 0;
    }

    int cmdMotorStop(const struct shell *sh, size_t argc, char **argv)
    {
        ARG_UNUSED(argc);
        ARG_UNUSED(argv);

        InsuBoxDevice *device = nullptr;
        const int devErr = getActiveDevice(sh, device);
        if (devErr != 0)
        {
            return devErr;
        }

        const char *stateName = device->getStateName();
        if (stateName == nullptr)
        {
            shell_error(sh, "Unknown pump state");
            return -EIO;
        }

        device->manualMotorStop();
        shell_print(sh, "Sent stop to motor (state was %s)", stateName);
        return 0;
    }

    SHELL_STATIC_SUBCMD_SET_CREATE(
        subMotorCmds, SHELL_CMD_ARG(status, NULL, "Show pump state and motor position", cmdMotorStatus, 1, 0),
        SHELL_CMD_ARG(setpos, NULL, "Set motor position: motor setpos <units>", cmdMotorSetPos, 2, 0),
        SHELL_CMD_ARG(clearpos, NULL, "Clear stored motor position", cmdMotorClearPos, 1, 0),
        SHELL_CMD_ARG(deliver, NULL, "Deliver relative units: motor deliver <units> [speed] [power]", cmdMotorDeliver,
                      2, 2),
        SHELL_CMD_ARG(move, NULL, "Move to absolute units: motor move <target_units> [speed] [power]", cmdMotorMove, 2,
                      2),
        SHELL_CMD_ARG(stop, NULL, "Stop active motor movement", cmdMotorStop, 1, 0), SHELL_SUBCMD_SET_END);

    SHELL_CMD_REGISTER(motor, &subMotorCmds, "Direct InsuBox stepper motor commands", NULL);
} // namespace
