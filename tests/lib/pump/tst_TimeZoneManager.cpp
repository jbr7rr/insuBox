#include "mocks/TestTimeZone.h"
#include <gtest/gtest.h>
#include <pump/TimeZoneManager.h>

using PhoneResult = TimeZoneManager::PhoneResult;

namespace
{
    constexpr time_t WINTER = 1800000000;        // 2027-01-15 08:00 UTC
    constexpr time_t SUMMER = 1814572800;        // 2027-07-03 00:00 UTC
    constexpr time_t SPRING_CHANGE = 1806195600; // 2027-03-28 01:00 UTC
    constexpr PhoneTimeZone AMSTERDAM_WINTER{60, 0};
    constexpr PhoneTimeZone AMSTERDAM_SUMMER{60, 60};
    constexpr PhoneTimeZone TOKYO{540, 0};
    constexpr PhoneTimeZone NEW_YORK_WINTER{-300, 0};

    class TimeZoneManagerTest : public ::testing::Test
    {
    protected:
        TimeZoneManager mManager{};

        void SetUp() override
        {
            ASSERT_TRUE(mManager.choose(placeSetting("Europe/Amsterdam")));
        }

        PhoneResult report(const PhoneTimeZone &zone, time_t now)
        {
            EXPECT_TRUE(mManager.onPhoneReport(zone));
            return mManager.evaluatePhone(now);
        }

        int32_t offsetMinutes(time_t now) const
        {
            return local_time::offsetSeconds(mManager.setting().zone(), now) / 60;
        }
    };
} // namespace

TEST_F(TimeZoneManagerTest, phone_Should_ChangeNothing_When_ItAgrees)
{
    EXPECT_EQ(report(AMSTERDAM_WINTER, WINTER), PhoneResult::NOTHING);
    EXPECT_EQ(report(AMSTERDAM_SUMMER, SUMMER), PhoneResult::NOTHING);
    EXPECT_EQ(mManager.setting().source, TimeZoneSource::PLACE);
}

TEST_F(TimeZoneManagerTest, phone_Should_Win_When_OnlyDstDiffers)
{
    EXPECT_EQ(report(AMSTERDAM_WINTER, SUMMER), PhoneResult::CHANGED);

    EXPECT_EQ(mManager.setting().source, TimeZoneSource::PHONE);
    EXPECT_EQ(offsetMinutes(SUMMER), 60);
    EXPECT_FALSE(mManager.waitingPhoneZone().has_value());
}

TEST_F(TimeZoneManagerTest, phone_Should_BeIgnored_When_ItsClockIsSlightlyOffAtAChange)
{
    EXPECT_EQ(report(AMSTERDAM_WINTER, SPRING_CHANGE + 5), PhoneResult::NOTHING);
    EXPECT_EQ(report(AMSTERDAM_SUMMER, SPRING_CHANGE - 5), PhoneResult::NOTHING);
    EXPECT_EQ(mManager.setting().source, TimeZoneSource::PLACE);

    EXPECT_EQ(report(AMSTERDAM_WINTER, SPRING_CHANGE + TimeZoneManager::CHANGE_TOLERANCE_SECONDS + 1),
              PhoneResult::CHANGED);
}

TEST_F(TimeZoneManagerTest, newZone_Should_WaitForTheUser_ByDefault)
{
    EXPECT_EQ(report(TOKYO, WINTER), PhoneResult::ASK_USER);

    ASSERT_TRUE(mManager.waitingPhoneZone().has_value());
    EXPECT_EQ(mManager.waitingPhoneZone()->standardOffsetMinutes, 540);
    EXPECT_EQ(offsetMinutes(WINTER), 60);
}

TEST_F(TimeZoneManagerTest, newZone_Should_BeUsedAtOnce_When_TheUserChoseAutomatic)
{
    mManager.setConfirmPhoneZone(false);

    EXPECT_EQ(report(TOKYO, WINTER), PhoneResult::CHANGED);

    EXPECT_EQ(offsetMinutes(WINTER), 540);
    EXPECT_FALSE(mManager.setting().confirmPhoneZone);
}

TEST_F(TimeZoneManagerTest, refusedZone_Should_NotAskAgain_UntilThePhoneReportsAnother)
{
    ASSERT_EQ(report(TOKYO, WINTER), PhoneResult::ASK_USER);

    mManager.refusePhoneZone();

    EXPECT_FALSE(mManager.waitingPhoneZone().has_value());
    EXPECT_EQ(report(TOKYO, WINTER), PhoneResult::NOTHING);
    EXPECT_EQ(report(NEW_YORK_WINTER, WINTER), PhoneResult::ASK_USER);
    EXPECT_EQ(report(AMSTERDAM_WINTER, WINTER), PhoneResult::NOTHING);
    EXPECT_FALSE(mManager.waitingPhoneZone().has_value());
    EXPECT_EQ(report(TOKYO, WINTER), PhoneResult::ASK_USER);
}

TEST_F(TimeZoneManagerTest, choosingAPlace_Should_AnswerTheWaitingZone)
{
    ASSERT_EQ(report(TOKYO, WINTER), PhoneResult::ASK_USER);
    ASSERT_TRUE(mManager.choose(placeSetting("Asia/Tokyo")));

    EXPECT_FALSE(mManager.waitingPhoneZone().has_value());
    EXPECT_EQ(report(TOKYO, WINTER), PhoneResult::NOTHING);
    EXPECT_EQ(offsetMinutes(WINTER), 540);
}

TEST_F(TimeZoneManagerTest, choosingAnotherPlace_Should_CountAsRefusingThePhone)
{
    ASSERT_EQ(report(TOKYO, WINTER), PhoneResult::ASK_USER);
    ASSERT_TRUE(mManager.choose(placeSetting("America/New_York")));

    EXPECT_EQ(report(TOKYO, WINTER), PhoneResult::NOTHING);
    EXPECT_EQ(offsetMinutes(WINTER), -300);
}

TEST_F(TimeZoneManagerTest, offsetSetByHand_Should_FollowThePhoneThroughDst)
{
    TimeZoneSetting byHand{};
    byHand.source = TimeZoneSource::OTHER;
    byHand.offsets = PhoneTimeZone{660, 0}; // Sydney in summer
    ASSERT_TRUE(mManager.choose(byHand));

    EXPECT_EQ(report(PhoneTimeZone{600, 60}, WINTER), PhoneResult::REFINED);
    EXPECT_EQ(offsetMinutes(WINTER), 660);
    EXPECT_EQ(report(PhoneTimeZone{600, 60}, WINTER), PhoneResult::NOTHING);
    EXPECT_EQ(report(PhoneTimeZone{600, 0}, SUMMER), PhoneResult::CHANGED);
    EXPECT_EQ(offsetMinutes(SUMMER), 600);
}

TEST_F(TimeZoneManagerTest, zoneNeverSet_Should_AskTheUser_AlsoForUtc)
{
    TimeZoneManager fresh{};

    ASSERT_TRUE(fresh.onPhoneReport(PhoneTimeZone{0, 0}));
    EXPECT_EQ(fresh.evaluatePhone(WINTER), PhoneResult::ASK_USER);
    EXPECT_FALSE(fresh.setting().isValid());
}

TEST_F(TimeZoneManagerTest, report_Should_BeUsedOnceAndOnlyWithAClock)
{
    ASSERT_TRUE(mManager.onPhoneReport(TOKYO));

    EXPECT_EQ(mManager.evaluatePhone(0), PhoneResult::NOTHING);
    EXPECT_EQ(mManager.evaluatePhone(WINTER), PhoneResult::ASK_USER);
    EXPECT_EQ(mManager.evaluatePhone(WINTER), PhoneResult::NOTHING);
}

TEST_F(TimeZoneManagerTest, invalidOffsets_Should_BeRefused)
{
    EXPECT_FALSE(mManager.onPhoneReport(PhoneTimeZone{61, 0}));
    EXPECT_FALSE(mManager.onPhoneReport(PhoneTimeZone{-735, 0}));
    EXPECT_FALSE(mManager.onPhoneReport(PhoneTimeZone{855, 0}));
    EXPECT_FALSE(mManager.onPhoneReport(PhoneTimeZone{840, 60}));
    EXPECT_FALSE(mManager.onPhoneReport(PhoneTimeZone{60, -60}));
    EXPECT_FALSE(mManager.onPhoneReport(PhoneTimeZone{60, 135}));

    TimeZoneSetting unknownPlace{};
    unknownPlace.source = TimeZoneSource::PLACE;
    unknownPlace.placeIndex = static_cast<uint8_t>(TIME_ZONE_PLACE_COUNT);
    EXPECT_FALSE(mManager.choose(unknownPlace));
    EXPECT_FALSE(mManager.choose(TimeZoneSetting{}));
    EXPECT_EQ(mManager.setting().source, TimeZoneSource::PLACE);
    EXPECT_EQ(offsetMinutes(WINTER), 60);
}
