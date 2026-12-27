#ifndef BT_PAIRING_STATE_H
#define BT_PAIRING_STATE_H

#include <cstdint>

/**
 * @brief State of the phone pairing window, or the result of a pairing attempt within it.
 */
enum class BtPairingState : uint8_t
{
    CLOSED,    ///< Window closed by the user or by timeout.
    OPEN,      ///< Window open, waiting for a phone.
    SUCCEEDED, ///< A phone paired; the window is closed and older phones are removed.
    FAILED     ///< An attempt failed; the window stays open.
};

#endif // BT_PAIRING_STATE_H
