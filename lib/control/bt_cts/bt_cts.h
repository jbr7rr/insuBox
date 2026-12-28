#ifndef BT_CTS_H
#define BT_CTS_H

#include <events/EventDispatcher.h>
#include <zephyr/bluetooth/gatt.h>

#define BT_UUID_CTS_LOCAL_TIME_INFO_VAL 0x2A0F
#define BT_UUID_CTS_LOCAL_TIME_INFO BT_UUID_DECLARE_16(BT_UUID_CTS_LOCAL_TIME_INFO_VAL)

namespace bt_cts
{

    /**
     * @brief Prepare the Current Time Service. The clock cannot be set by a phone before this.
     *
     * @param dispatcher Dispatcher used to tell PumpService that the clock was set.
     */
    void init(EventDispatcher &dispatcher);

} // namespace bt_cts

#endif // BT_CTS_H
