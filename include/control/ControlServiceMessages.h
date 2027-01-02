#ifndef CONTROL_SERVICE_MESSAGES_H
#define CONTROL_SERVICE_MESSAGES_H

#include <cstdint>

#ifdef CONFIG_IB_SHELL
/**
 * @brief Shell-only test event that overrides the 24-bit IDD Features flags field.
 */
struct SetIddFeaturesOverride
{
    uint32_t flags{0U}; ///< 24-bit IDS feature flags value (bits 24..31 must be zero).
};
#endif

#endif // CONTROL_SERVICE_MESSAGES_H
