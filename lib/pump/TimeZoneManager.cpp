#include <pump/TimeZoneManager.h>
#include <utils/TimeZonePlaces.h>

namespace
{
    constexpr int16_t MAX_DST_OFFSET_MINUTES = 120;
    constexpr int32_t SECONDS_PER_MINUTE = 60;

    bool isStep(int16_t minutes)
    {
        return minutes % TimeZone::OFFSET_STEP_MINUTES == 0;
    }
} // namespace

bool PhoneTimeZone::isValid() const
{
    if (!isStep(standardOffsetMinutes) || !isStep(dstOffsetMinutes))
    {
        return false;
    }
    if (standardOffsetMinutes < TimeZone::MIN_OFFSET_MINUTES || standardOffsetMinutes > TimeZone::MAX_OFFSET_MINUTES)
    {
        return false;
    }
    return dstOffsetMinutes >= 0 && dstOffsetMinutes <= MAX_DST_OFFSET_MINUTES &&
           totalMinutes() <= TimeZone::MAX_OFFSET_MINUTES;
}

bool TimeZoneSetting::isValid() const
{
    switch (source)
    {
    case TimeZoneSource::PLACE:
        return placeIndex < TIME_ZONE_PLACES.size();
    case TimeZoneSource::OTHER:
    case TimeZoneSource::PHONE:
        return offsets.isValid();
    case TimeZoneSource::NOT_SET:
    default:
        return false;
    }
}

TimeZone TimeZoneSetting::zone() const
{
    if (!isValid())
    {
        return TimeZone{};
    }
    if (source == TimeZoneSource::PLACE)
    {
        return TIME_ZONE_PLACES[placeIndex].zone;
    }
    TimeZone fixed{};
    fixed.standardOffsetMinutes = offsets.totalMinutes();
    return fixed;
}

void TimeZoneManager::restore(const TimeZoneSetting &setting)
{
    const bool confirm = setting.confirmPhoneZone;
    mSetting = setting.isValid() ? setting : TimeZoneSetting{};
    mSetting.confirmPhoneZone = confirm;
}

bool TimeZoneManager::choose(const TimeZoneSetting &chosen)
{
    if (!chosen.isValid())
    {
        return false;
    }
    const bool confirm = mSetting.confirmPhoneZone;
    mSetting = chosen;
    mSetting.confirmPhoneZone = confirm;
    // The user has seen the phone's time zone. If they chose another one, that counts as refusing it.
    refusePhoneZone();
    return true;
}

void TimeZoneManager::setConfirmPhoneZone(bool confirm)
{
    mSetting.confirmPhoneZone = confirm;
}

bool TimeZoneManager::onPhoneReport(const PhoneTimeZone &reported)
{
    if (!reported.isValid())
    {
        return false;
    }
    mReport = reported;
    return true;
}

TimeZoneManager::PhoneResult TimeZoneManager::evaluatePhone(time_t now)
{
    if (!mReport.has_value() || now <= 0)
    {
        return PhoneResult::NOTHING;
    }
    const PhoneTimeZone phone = *mReport;
    mReport.reset();
    return compareWithPhone(phone, now);
}

TimeZoneManager::PhoneResult TimeZoneManager::compareWithPhone(const PhoneTimeZone &phone, time_t now)
{
    const TimeZone zone = mSetting.zone();
    const int32_t phoneSeconds = static_cast<int32_t>(phone.totalMinutes()) * SECONDS_PER_MINUTE;
    if (mSetting.isValid() && local_time::offsetSeconds(zone, now) == phoneSeconds)
    {
        mWaiting.reset();
        mRefusedStandardOffset.reset();
        const bool sameSplit = mSetting.offsets.standardOffsetMinutes == phone.standardOffsetMinutes;
        if (mSetting.source == TimeZoneSource::PLACE || sameSplit)
        {
            return PhoneResult::NOTHING;
        }
        // An offset set by hand: learn which part is daylight saving time, so its next change is recognised.
        mSetting.offsets = phone;
        return PhoneResult::REFINED;
    }

    const int16_t standardOffset = (mSetting.source == TimeZoneSource::PLACE) ? zone.standardOffsetMinutes
                                                                              : mSetting.offsets.standardOffsetMinutes;
    if (mSetting.isValid() && standardOffset == phone.standardOffsetMinutes)
    {
        mWaiting.reset();
        const bool changeIsNear = local_time::offsetSeconds(zone, now - CHANGE_TOLERANCE_SECONDS) == phoneSeconds ||
                                  local_time::offsetSeconds(zone, now + CHANGE_TOLERANCE_SECONDS) == phoneSeconds;
        if (changeIsNear)
        {
            return PhoneResult::NOTHING;
        }
        usePhone(phone);
        return PhoneResult::CHANGED;
    }

    if (!mSetting.confirmPhoneZone)
    {
        usePhone(phone);
        return PhoneResult::CHANGED;
    }
    if (mRefusedStandardOffset == phone.standardOffsetMinutes)
    {
        return PhoneResult::NOTHING;
    }
    mWaiting = phone;
    return PhoneResult::ASK_USER;
}

void TimeZoneManager::usePhone(const PhoneTimeZone &phone)
{
    mSetting.source = TimeZoneSource::PHONE;
    mSetting.placeIndex = 0U;
    mSetting.offsets = phone;
    mWaiting.reset();
    mRefusedStandardOffset.reset();
}

void TimeZoneManager::refusePhoneZone()
{
    if (mWaiting.has_value())
    {
        mRefusedStandardOffset = mWaiting->standardOffsetMinutes;
        mWaiting.reset();
    }
}
