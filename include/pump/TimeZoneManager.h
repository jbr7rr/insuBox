#ifndef TIME_ZONE_MANAGER_H
#define TIME_ZONE_MANAGER_H

#include <cstdint>
#include <ctime>
#include <optional>
#include <pump/TimeZoneSetting.h>

/**
 * @brief Decides which time zone the pump uses when the user and the phone both have a say.
 *
 * @details The phone may correct daylight saving time. Another standard offset means the user travelled (or the phone
 * is wrong), so that is only used at once when the user chose so. No locking and no storage.
 */
class TimeZoneManager
{
public:
    enum class PhoneResult : uint8_t
    {
        NOTHING,  ///< The phone agrees, was refused before, or cannot be compared yet
        CHANGED,  ///< The pump now uses another local time
        REFINED,  ///< Same local time, but the setting has to be saved
        ASK_USER, ///< The user has to accept or refuse the phone's time zone
    };

    /// Around a change the phone may be a bit early or late. Wait instead of switching back and forth.
    static constexpr int32_t CHANGE_TOLERANCE_SECONDS = 600;

    /**
     * @brief Get the time zone in use.
     *
     * @return Current setting.
     */
    const TimeZoneSetting &setting() const
    {
        return mSetting;
    }

    /**
     * @brief Load the stored setting at startup.
     *
     * @param setting Stored setting.
     */
    void restore(const TimeZoneSetting &setting);

    /**
     * @brief Use the time zone the user chose. The choice between asking and automatic stays the same.
     *
     * @param chosen New time zone.
     * @return False if @p chosen is not valid; nothing changes then.
     */
    bool choose(const TimeZoneSetting &chosen);

    /**
     * @brief Set whether a new time zone from the phone needs confirmation.
     *
     * @param confirm True to ask the user first.
     */
    void setConfirmPhoneZone(bool confirm);

    /**
     * @brief Remember what the phone reported. `evaluatePhone()` decides what to do with it.
     *
     * @param reported Offsets from the phone.
     * @return False if the offsets are not valid; the report is ignored then.
     */
    bool onPhoneReport(const PhoneTimeZone &reported);

    /**
     * @brief Compare the last report from the phone with the pump. Needs a clock that is right.
     *
     * @param now UTC time in seconds.
     * @return What changed. A report is used only once.
     */
    PhoneResult evaluatePhone(time_t now);

    /**
     * @brief Forget the last report from the phone, for example when the result could not be saved.
     */
    void discardReport()
    {
        mReport.reset();
    }

    /**
     * @brief Get the phone's time zone that waits for the user.
     *
     * @return Offsets from the phone, or `std::nullopt` if there is nothing to decide.
     */
    const std::optional<PhoneTimeZone> &waitingPhoneZone() const
    {
        return mWaiting;
    }

    /**
     * @brief Keep the pump's time zone. The user is not asked again until the phone reports another one.
     */
    void refusePhoneZone();

private:
    PhoneResult compareWithPhone(const PhoneTimeZone &phone, time_t now);
    void usePhone(const PhoneTimeZone &phone);

    TimeZoneSetting mSetting{};
    std::optional<PhoneTimeZone> mReport{};
    std::optional<PhoneTimeZone> mWaiting{};
    std::optional<int16_t> mRefusedStandardOffset{};
};

#endif // TIME_ZONE_MANAGER_H
