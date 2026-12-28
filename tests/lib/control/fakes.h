#ifndef CONTROL_FAKES_H
#define CONTROL_FAKES_H

#include <cstdint>
#include <optional>

/// Settings storage in RAM. Set an error to make loading or saving fail.
struct FakeSettings
{
    std::optional<uint16_t> stored{};
    int loadError{0};
    int saveError{0};
    int saves{0};
};

extern FakeSettings gSettings;

#endif // CONTROL_FAKES_H
