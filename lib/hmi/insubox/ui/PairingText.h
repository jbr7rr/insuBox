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
     * @brief Texts on the "Pair phone" page.
     */
    struct PairingText
    {
        const char *status;
        const char *detail;
    };

    /**
     * @brief Choose the texts for the "Pair phone" page.
     *
     * @param state Latest pairing state.
     * @param remainingSec Seconds left in the pairing window.
     * @param hasBondedPhone True if a phone is already paired and would be replaced.
     * @return Status and detail text.
     */
    constexpr PairingText pairingText(BtPairingState state, uint32_t remainingSec, bool hasBondedPhone)
    {
        if (state == BtPairingState::SUCCEEDED)
        {
            return {"Phone paired", "Go back to finish"};
        }
        if (state == BtPairingState::CLOSED || remainingSec == 0U)
        {
            return {"Pairing closed", "Go back to try again"};
        }
        if (state == BtPairingState::FAILED)
        {
            return {"Pairing failed", "Try again on your phone"};
        }
        return {"Waiting for phone", hasBondedPhone ? "Replaces the current phone" : "Select InsuBox on your phone"};
    }

    /**
     * @brief Format the time left in the pairing window as minutes and seconds.
     *
     * @param out Output buffer, set to an empty string when no time is left.
     * @param size Size of `out`.
     * @param remainingSec Seconds left.
     */
    inline void formatCountdown(char *out, size_t size, uint32_t remainingSec)
    {
        if (out == nullptr || size == 0U)
        {
            return;
        }
        out[0] = '\0';
        if (remainingSec > 0U)
        {
            snprintf(out, size, "%u:%02u", static_cast<unsigned>(remainingSec / 60U),
                     static_cast<unsigned>(remainingSec % 60U));
        }
    }
} // namespace hmi_ui

#endif // PAIRING_TEXT_H
