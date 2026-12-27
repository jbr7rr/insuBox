#ifndef PAIRING_TEXT_H
#define PAIRING_TEXT_H

#include <ble/BtPairingState.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace hmi_ui
{
    constexpr uint32_t MAX_PASSKEY = 999999U;

    /**
     * @brief Format the passkey as shown on the phone: always six digits, leading zeros included.
     *
     * @param out Output buffer.
     * @param size Size of `out`, at least 7 bytes.
     * @param passkey Passkey to show.
     * @return True on success, false if the buffer is too small or the passkey is out of range.
     */
    inline bool formatPasskey(char *out, size_t size, uint32_t passkey)
    {
        if (out == nullptr || size < 7U || passkey > MAX_PASSKEY)
        {
            return false;
        }
        return snprintf(out, size, "%06u", static_cast<unsigned>(passkey)) == 6;
    }

    /**
     * @brief Status text for the "Pair phone" page.
     *
     * @param out Output buffer.
     * @param size Size of `out`.
     * @param state Latest pairing state.
     * @param remainingSec Seconds left in the pairing window.
     * @param hasBondedPhone True if a phone is already paired and would be replaced.
     */
    inline void formatPairingStatus(char *out, size_t size, BtPairingState state, uint32_t remainingSec,
                                    bool hasBondedPhone)
    {
        if (out == nullptr || size == 0U)
        {
            return;
        }
        if (state == BtPairingState::SUCCEEDED)
        {
            snprintf(out, size, "Phone paired");
            return;
        }
        if (state == BtPairingState::CLOSED || remainingSec == 0U)
        {
            snprintf(out, size, "Pairing closed.\nGo back to try again.");
            return;
        }
        const char *hint = hasBondedPhone ? "Replaces current phone" : "Select InsuBox on phone";
        if (state == BtPairingState::FAILED)
        {
            hint = "Pairing failed, try again";
        }
        snprintf(out, size, "%s\nOpen for %u:%02u", hint, static_cast<unsigned>(remainingSec / 60U),
                 static_cast<unsigned>(remainingSec % 60U));
    }
} // namespace hmi_ui

#endif // PAIRING_TEXT_H
