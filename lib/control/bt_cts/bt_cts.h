#ifndef BT_CTS_H
#define BT_CTS_H

#include <events/EventDispatcher.h>
#include <pump/TimeZoneSetting.h>
#include <zephyr/bluetooth/gatt.h>

#define BT_UUID_CTS_LOCAL_TIME_INFO_VAL 0x2A0F
#define BT_UUID_CTS_LOCAL_TIME_INFO BT_UUID_DECLARE_16(BT_UUID_CTS_LOCAL_TIME_INFO_VAL)

namespace bt_cts
{

    /**
     * @brief Prepare the Current Time Service. The clock cannot be set by a phone before this.
     *
     * @param dispatcher Dispatcher used to ask PumpService to set the clock or the time zone.
     */
    void init(EventDispatcher &dispatcher);

    /**
     * @brief Take over the pump's time zone, so a phone can read it.
     *
     * @param timeZone Time zone the pump uses now.
     */
    void update(const TimeZoneSetting &timeZone);

    /**
     * @brief Notify subscribed phones that the Current Time value changed.
     *
     * @param adjustReason Bitfield from `CurrentTimeAdjustReason`.
     */
    void notifyCurrentTime(uint8_t adjustReason);

} // namespace bt_cts

#endif // BT_CTS_H
