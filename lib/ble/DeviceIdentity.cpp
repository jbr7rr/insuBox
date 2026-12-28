#include "DeviceIdentity.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/util.h>

#define LOG_LEVEL LOG_LEVEL_INF
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_device_identity);

namespace
{
    constexpr size_t SYSTEM_IDENTIFIER_LENGTH = 5U;

    bool isValid(const uint8_t *id, size_t length)
    {
        return id != nullptr && length > 0U && length <= device_identity::MAX_ID_LENGTH;
    }
} // namespace

std::array<char, device_identity::SERIAL_LENGTH> device_identity::serialNumber(const uint8_t *id, size_t length)
{
    std::array<char, SERIAL_LENGTH> text{};
    if (!isValid(id, length))
    {
        return text;
    }
    size_t used = static_cast<size_t>(snprintf(text.data(), text.size(), "IB-"));
    for (size_t i = 0U; i < length; ++i)
    {
        used += static_cast<size_t>(snprintf(&text[used], text.size() - used, "%02X", id[i]));
    }
    return text;
}

uint64_t device_identity::systemIdentifier(const uint8_t *id, size_t length)
{
    uint64_t value = 0U;
    if (!isValid(id, length))
    {
        return value;
    }
    for (size_t i = length - MIN(length, SYSTEM_IDENTIFIER_LENGTH); i < length; ++i)
    {
        value = (value << 8U) | id[i];
    }
    return value;
}

int device_identity::publish()
{
    std::array<uint8_t, MAX_ID_LENGTH> id{};
    const ssize_t length = hwinfo_get_device_id(id.data(), id.size());
    if (length <= 0)
    {
        LOG_ERR("No chip ID (err %d)", static_cast<int>(length));
        return (length < 0) ? static_cast<int>(length) : -ENODATA;
    }
    const auto serial = serialNumber(id.data(), static_cast<size_t>(length));
    const uint64_t identifier = systemIdentifier(id.data(), static_cast<size_t>(length));
    int err = settings_runtime_set("bt/dis/serial", serial.data(), strlen(serial.data()));
    if (err == 0)
    {
        err = settings_runtime_set("bt/dis/sysid_identifier", &identifier, sizeof(identifier));
    }
    if (err != 0)
    {
        LOG_ERR("Failed to set the serial number (err %d)", err);
    }
    return err;
}
