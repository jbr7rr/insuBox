#include "VfbEncoderHarness.h"
#include <TimeScreen.h>
#include <TimeText.h>
#include <UiTheme.h>
#include <array>
#include <cstring>
#include <gtest/gtest.h>
#include <lvgl.h>
#include <string>

namespace
{
    using View = hmi_ui::TimeScreen::ViewMode;

    constexpr time_t WINTER = 1767268800;        // 2026-01-01 12:00 UTC
    constexpr time_t SPRING_CHANGE = 1806195600; // 2027-03-28 01:00 UTC, Amsterdam 02:00 -> 03:00
    constexpr time_t AUTUMN_CHANGE = 1824944400; // 2027-10-31 01:00 UTC, Amsterdam 03:00 -> 02:00

    uint8_t placeIndex(const char *name)
    {
        for (size_t i = 0U; i < TIME_ZONE_PLACES.size(); ++i)
        {
            if (std::strcmp(TIME_ZONE_PLACES[i].name, name) == 0)
            {
                return static_cast<uint8_t>(i);
            }
        }
        ADD_FAILURE() << name;
        return 0U;
    }

    class TimeScreenVfbTest : public ::testing::Test
    {
    protected:
        hmi_test::VfbEncoderHarness mInput{};
        hmi_ui::TimeScreen mScreen{};
        hmi_ui::TimeScreenCallbacks mCallbacks{};
        HmiState mState{};
        std::optional<time_t> mTime{};
        std::optional<TimeZoneSetting> mZone{};
        std::optional<bool> mConfirm{};
        int mClosed{0};

        void SetUp() override
        {
            if (lv_display_get_default() == nullptr)
            {
                lv_init();
                static std::array<uint16_t, static_cast<size_t>(hmi_ui::DISPLAY_WIDTH * hmi_ui::DISPLAY_HEIGHT)> buf{};
                lv_display_t *disp = lv_display_create(hmi_ui::DISPLAY_WIDTH, hmi_ui::DISPLAY_HEIGHT);
                lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
                lv_display_set_buffers(disp, buf.data(), nullptr, sizeof(buf), LV_DISPLAY_RENDER_MODE_PARTIAL);
                lv_display_set_flush_cb(
                    disp, [](lv_display_t *d, const lv_area_t *, uint8_t *) { lv_display_flush_ready(d); });
                lv_group_set_default(lv_group_create());
            }
            lv_obj_clean(lv_screen_active());
            mInput.init(lv_group_get_default());
            mState.hasPumpState = true;
            mState.pump.timeZone.source = TimeZoneSource::PLACE;
            mState.pump.timeZone.placeIndex = placeIndex("Europe/Amsterdam");
            mCallbacks.userData = this;
            mCallbacks.onSetDateTime = [](void *self, time_t utc) {
                static_cast<TimeScreenVfbTest *>(self)->mTime = utc;
            };
            mCallbacks.onSetTimeZone = [](void *self, const TimeZoneSetting &setting) {
                static_cast<TimeScreenVfbTest *>(self)->mZone = setting;
            };
            mCallbacks.onSetConfirmPhoneZone = [](void *self, bool confirm) {
                static_cast<TimeScreenVfbTest *>(self)->mConfirm = confirm;
            };
            mCallbacks.onClose = [](void *self) { ++static_cast<TimeScreenVfbTest *>(self)->mClosed; };
        }

        void TearDown() override
        {
            mScreen.reset();
            lv_obj_clean(lv_screen_active());
            mInput.cleanup();
        }

        void open(time_t now, View view = View::MENU)
        {
            mScreen.create(lv_screen_active(), mState, now, mCallbacks, view);
        }

        void pressSetWithoutChanges()
        {
            mInput.pressDown(5);
            mInput.clickEnter();
        }

        std::string title() const
        {
            return lv_label_get_text(mScreen.titleLabel());
        }
    };
} // namespace

TEST_F(TimeScreenVfbTest, dateTime_Should_BeEnteredInLocalTime)
{
    // Arrange
    open(WINTER);

    // Act
    mInput.pressDown();
    mInput.clickEnter();
    ASSERT_EQ(mScreen.viewMode(), View::DATE_TIME);
    pressSetWithoutChanges();

    // Assert: 13:00 in Amsterdam is 12:00 UTC again
    EXPECT_EQ(mTime, WINTER);
    EXPECT_EQ(mScreen.viewMode(), View::MENU);
}

TEST_F(TimeScreenVfbTest, dateTime_Should_AskForTheTimeZoneFirst)
{
    // Arrange
    mState.pump.timeZone = {};
    open(WINTER);

    // Act
    mInput.pressDown();
    mInput.clickEnter();

    // Assert
    EXPECT_EQ(mScreen.viewMode(), View::REGION);
}

TEST_F(TimeScreenVfbTest, dateTime_Should_AskWhichOne_When_TheHourComesTwice)
{
    for (const bool second : {false, true})
    {
        // Arrange: 02:30, the first time
        open(AUTUMN_CHANGE - 1800, View::DATE_TIME);

        // Act
        pressSetWithoutChanges();
        ASSERT_EQ(mScreen.viewMode(), View::WHICH_HOUR);
        EXPECT_EQ(title(), "02:30 comes twice");
        mInput.pressDown(second ? 1 : 0);
        mInput.clickEnter();

        // Assert
        EXPECT_EQ(mTime, AUTUMN_CHANGE + (second ? 1800 : -1800));
        mScreen.reset();
        lv_obj_clean(lv_screen_active());
    }
}

TEST_F(TimeScreenVfbTest, dateTime_Should_BeRefused_When_TheHourIsSkipped)
{
    // Arrange: 01:30, one step up makes it 02:30
    open(SPRING_CHANGE - 1800, View::DATE_TIME);

    // Act
    mInput.pressDown(3);
    mInput.clickEnter();
    mInput.pressUp();
    mInput.longPressEnter();
    mInput.pressDown(2);
    mInput.clickEnter();

    // Assert
    EXPECT_FALSE(mTime.has_value());
    EXPECT_EQ(mScreen.viewMode(), View::DATE_TIME);
    EXPECT_EQ(title(), "Skipped: summer time starts");
}

TEST_F(TimeScreenVfbTest, place_Should_BeChosenByRegion)
{
    // Arrange
    open(WINTER);

    // Act: region North America, first place
    mInput.clickEnter();
    ASSERT_EQ(mScreen.viewMode(), View::REGION);
    mInput.pressDown();
    mInput.clickEnter();
    ASSERT_EQ(mScreen.viewMode(), View::PLACE);
    mInput.clickEnter();

    // Assert
    ASSERT_TRUE(mZone.has_value());
    EXPECT_EQ(mZone->source, TimeZoneSource::PLACE);
    EXPECT_EQ(mZone->placeIndex, placeIndex("Pacific/Honolulu"));
    EXPECT_EQ(mScreen.viewMode(), View::MENU);
}

TEST_F(TimeScreenVfbTest, everyPlace_Should_BeInARegionThatCanBeOpened)
{
    size_t reachable = 0U;
    for (int region = 0; region < 6; ++region)
    {
        open(WINTER, View::REGION);
        mInput.pressDown(static_cast<int16_t>(region));
        mInput.clickEnter();
        ASSERT_EQ(mScreen.viewMode(), View::PLACE);
        lv_refr_now(lv_display_get_default());
        lv_obj_t *root = lv_obj_get_child(lv_screen_active(), 0);
        reachable += lv_obj_get_child_count(lv_obj_get_child(root, 1));
        mScreen.reset();
        lv_obj_clean(lv_screen_active());
    }
    EXPECT_EQ(reachable, TIME_ZONE_PLACES.size());
}

TEST_F(TimeScreenVfbTest, offset_Should_BeSetByHand)
{
    // Arrange
    mState.pump.timeZone.source = TimeZoneSource::OTHER;
    mState.pump.timeZone.offsets.standardOffsetMinutes = -210;
    open(WINTER, View::OFFSET);

    // Act
    mInput.pressDown(2);
    mInput.clickEnter();

    // Assert
    ASSERT_TRUE(mZone.has_value());
    EXPECT_EQ(mZone->source, TimeZoneSource::OTHER);
    EXPECT_EQ(mZone->offsets.standardOffsetMinutes, -210);
}

TEST_F(TimeScreenVfbTest, phoneZone_Should_OfferMatchingPlacesAndFollowingThePhone)
{
    // Arrange
    mState.pump.waitingPhoneZone = PhoneTimeZone{540, 0};

    // Act: the only place at UTC+9 without daylight saving time
    open(WINTER, View::PHONE_ZONE);
    EXPECT_EQ(title(), "Phone's zone: UTC+9");
    mInput.clickEnter();

    // Assert
    ASSERT_TRUE(mZone.has_value());
    EXPECT_EQ(mZone->placeIndex, placeIndex("Asia/Tokyo"));
    EXPECT_EQ(mClosed, 1);

    // Act
    open(WINTER, View::PHONE_ZONE);
    mInput.pressDown();
    mInput.clickEnter();

    // Assert
    EXPECT_EQ(mZone->source, TimeZoneSource::PHONE);
    EXPECT_EQ(mZone->offsets.standardOffsetMinutes, 540);
}

TEST_F(TimeScreenVfbTest, phoneZone_Should_Close_When_ItIsNoLongerWaiting)
{
    mState.pump.waitingPhoneZone = PhoneTimeZone{540, 0};
    open(WINTER, View::PHONE_ZONE);

    mScreen.updateState(mState);
    EXPECT_EQ(mClosed, 0);
    mState.pump.waitingPhoneZone.reset();
    mScreen.updateState(mState);

    EXPECT_EQ(mClosed, 1);
    EXPECT_FALSE(mZone.has_value());
}

TEST_F(TimeScreenVfbTest, phoneZone_Should_NeverConfirmAnotherZoneThanItShows)
{
    // Arrange
    mState.pump.waitingPhoneZone = PhoneTimeZone{540, 0};
    open(WINTER, View::PHONE_ZONE);
    mInput.pressDown();

    // Act: the phone moves on, then the user presses Enter
    mState.pump.waitingPhoneZone = PhoneTimeZone{-300, 0};
    mScreen.updateState(mState);

    // Assert: the page is left, so the user is asked again
    EXPECT_EQ(mClosed, 1);
    EXPECT_FALSE(mZone.has_value());
}

TEST_F(TimeScreenVfbTest, dateTime_Should_StartAgain_When_TheTimeZoneChanges)
{
    for (const bool chooser : {false, true})
    {
        // Arrange
        mState.pump.timeZone.placeIndex = placeIndex("Europe/Amsterdam");
        const time_t start = chooser ? (AUTUMN_CHANGE - 1800) : WINTER;
        open(start, View::DATE_TIME);
        if (chooser)
        {
            pressSetWithoutChanges();
            ASSERT_EQ(mScreen.viewMode(), View::WHICH_HOUR);
        }

        // Act
        mState.pump.timeZone.placeIndex = placeIndex("Asia/Tokyo");
        mScreen.updateState(mState);

        // Assert: the same moment, shown in the new zone
        EXPECT_FALSE(mTime.has_value());
        ASSERT_EQ(mScreen.viewMode(), View::DATE_TIME);
        EXPECT_EQ(title(), "Zone changed, check time");
        pressSetWithoutChanges();
        EXPECT_EQ(mTime, start);
        mTime.reset();
        mScreen.reset();
        lv_obj_clean(lv_screen_active());
    }
}

TEST_F(TimeScreenVfbTest, travelSetting_Should_Toggle)
{
    open(WINTER);
    mInput.pressDown(2);
    mInput.clickEnter();
    EXPECT_EQ(mConfirm, false);

    mState.pump.timeZone.confirmPhoneZone = false;
    mScreen.updateState(mState);
    mInput.clickEnter();
    EXPECT_EQ(mConfirm, true);
}

TEST(TimeTextTest, offsets_Should_BeReadable)
{
    char text[32];
    hmi_ui::formatUtcOffset(330, text, sizeof(text));
    EXPECT_STREQ(text, "UTC+5:30");
    hmi_ui::formatUtcOffset(-210, text, sizeof(text));
    EXPECT_STREQ(text, "UTC-3:30");
    hmi_ui::formatUtcOffset(0, text, sizeof(text));
    EXPECT_STREQ(text, "UTC+0");
    hmi_ui::formatTimeZone(TimeZoneSetting{}, text, sizeof(text));
    EXPECT_STREQ(text, "Not set");
}
