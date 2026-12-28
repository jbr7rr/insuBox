#include "CurrentTimeWriter.h"
#include "CurrentTimeCodec.h"

#include <pump/PumpServiceMessages.h>

namespace bt_cts
{
    SetTimeResult writeCurrentTime(const uint8_t *data, size_t len, EventDispatcher &dispatcher,
                                   int (*setClock)(time_t time))
    {
        if (data == nullptr || len != CURRENT_TIME_LEN)
        {
            return SetTimeResult::WRONG_LENGTH;
        }
        const auto time = decodeCurrentTime(data, len);
        if (!time.has_value())
        {
            return SetTimeResult::INVALID_TIME;
        }
        if (setClock == nullptr || setClock(*time) != 0)
        {
            return SetTimeResult::CLOCK_FAILED;
        }
        dispatcher.dispatch(RequestPumpState{});
        return SetTimeResult::OK;
    }
} // namespace bt_cts
