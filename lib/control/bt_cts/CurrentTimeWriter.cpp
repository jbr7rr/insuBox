#include "CurrentTimeWriter.h"
#include "CurrentTimeCodec.h"

#include <pump/PumpServiceMessages.h>
#include <zephyr/sys/byteorder.h>

namespace
{
    constexpr int8_t UNKNOWN_ZONE = -128;
    constexpr uint8_t UNKNOWN_DST = 255U;
    constexpr int32_t STEP_MINUTES = 15;
    constexpr int32_t SECONDS_PER_MINUTE = 60;
    constexpr time_t READ_BACK_TOLERANCE_SECONDS = 2;

    bool isKnownDst(uint8_t steps)
    {
        return steps == 0U || steps == 2U || steps == 4U || steps == 8U; // The only values the standard has
    }
} // namespace

namespace bt_cts
{
    std::optional<CurrentTimeValue> encodeCurrentTime(time_t utc, const TimeZoneSetting &setting, uint8_t adjustReason)
    {
        const time_t localTime = setting.isValid() ? utc + local_time::offsetSeconds(setting.zone(), utc) : utc;
        return encodeCurrentTime(localTime, adjustReason);
    }

    SetTimeResult writeCurrentTime(const uint8_t *data, size_t len, EventDispatcher &dispatcher, const IClock &clock,
                                   const TimeZoneSetting &setting)
    {
        if (data == nullptr || len != CURRENT_TIME_LEN)
        {
            return SetTimeResult::WRONG_LENGTH;
        }
        const auto time = decodeCurrentTime(data, len);
        if (!time.has_value())
        {
            return SetTimeResult::INVALID_VALUE;
        }
        time_t utc = *time;
        if (setting.isValid())
        {
            const TimeZone zone = setting.zone();
            const CivilTime local{
                .year = static_cast<int32_t>(sys_get_le16(data)),
                .month = data[2],
                .day = data[3],
                .hour = data[4],
                .minute = data[5],
                .second = data[6],
            };
            const UtcMatches matches = local_time::toUtc(zone, local);
            if (matches.count == 0U)
            {
                return SetTimeResult::INVALID_VALUE;
            }
            utc = matches.first;
            if (matches.count == 2U &&
                local_time::offsetSeconds(zone, clock.now()) == local_time::offsetSeconds(zone, matches.second))
            {
                utc = matches.second;
            }
        }
        dispatcher.dispatch(SetClock{utc}); // PumpService sets the clock before this returns
        const time_t now = clock.now();
        const bool isSet = now >= utc && now <= utc + READ_BACK_TOLERANCE_SECONDS;
        return isSet ? SetTimeResult::OK : SetTimeResult::CLOCK_FAILED;
    }

    SetTimeResult writeLocalTime(const uint8_t *data, size_t len, EventDispatcher &dispatcher)
    {
        if (data == nullptr || len != LOCAL_TIME_LEN)
        {
            return SetTimeResult::WRONG_LENGTH;
        }
        const auto zoneSteps = static_cast<int8_t>(data[0]);
        if (zoneSteps == UNKNOWN_ZONE || !isKnownDst(data[1]))
        {
            return SetTimeResult::INVALID_VALUE;
        }
        PhoneTimeZone zone{};
        zone.standardOffsetMinutes = static_cast<int16_t>(zoneSteps * STEP_MINUTES);
        zone.dstOffsetMinutes = static_cast<int16_t>(data[1] * STEP_MINUTES);
        if (!zone.isValid())
        {
            return SetTimeResult::INVALID_VALUE;
        }
        dispatcher.dispatch(PhoneTimeZoneReport{zone});
        return SetTimeResult::OK;
    }

    LocalTimeValue encodeLocalTime(const TimeZoneSetting &setting, time_t now)
    {
        if (!setting.isValid())
        {
            return {static_cast<uint8_t>(UNKNOWN_ZONE), UNKNOWN_DST};
        }
        int32_t standardMinutes = setting.offsets.standardOffsetMinutes;
        int32_t dstMinutes = setting.offsets.dstOffsetMinutes;
        if (setting.source == TimeZoneSource::PLACE)
        {
            const TimeZone zone = setting.zone();
            standardMinutes = zone.standardOffsetMinutes;
            dstMinutes = local_time::offsetSeconds(zone, now) / SECONDS_PER_MINUTE - standardMinutes;
        }
        return {static_cast<uint8_t>(standardMinutes / STEP_MINUTES), static_cast<uint8_t>(dstMinutes / STEP_MINUTES)};
    }
} // namespace bt_cts
