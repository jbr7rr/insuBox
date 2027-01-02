#ifndef CONTROL_FAKES_H
#define CONTROL_FAKES_H

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

/// Settings storage in RAM. Set an error to make loading or saving fail.
struct FakeSettings
{
    std::optional<uint16_t> stored{};
    std::optional<std::array<uint8_t, 8>> featuresStored{};
    int loadError{0};
    int saveError{0};
    int saves{0};
};

extern FakeSettings gSettings;

/// Reset the fake GATT notification recorder and optional error injection.
void resetFakeGattNotify(int error = 0, int successesBeforeError = 0);

/// Return all payloads delivered through the fake `bt_gatt_notify_cb()`.
const std::vector<std::vector<uint8_t>> &fakeGattNotifications();

#endif // CONTROL_FAKES_H
