#include "TimeScreen.h"
#include "SettingsWidgets.h"
#include "TimeText.h"
#include "UiTheme.h"

#include <algorithm>
#include <array>
#include <cstdio>

namespace hmi_ui
{
    namespace
    {
        constexpr time_t FIRST_USABLE_TIME = 1704067200; // 2024-01-01 00:00 UTC
        constexpr time_t DEFAULT_TIME = 1767268800;      // 2026-01-01 12:00 UTC
        constexpr int32_t MIN_YEAR = 2024;
        constexpr int32_t MAX_YEAR = 2099;
        constexpr int32_t SECONDS_PER_MINUTE = 60;
        constexpr int32_t MINUTES_PER_HOUR = 60;
        constexpr const char *ASK_FIRST = "Ask first";
        constexpr const char *AUTOMATIC = "Automatic";

        struct Region
        {
            TimeZoneRegion region;
            const char *label;
        };

        constexpr std::array<Region, 6> REGIONS = {{
            {TimeZoneRegion::EUROPE, "Europe"},
            {TimeZoneRegion::NORTH_AMERICA, "North America"},
            {TimeZoneRegion::SOUTH_AMERICA, "South America"},
            {TimeZoneRegion::AFRICA, "Africa"},
            {TimeZoneRegion::ASIA, "Asia"},
            {TimeZoneRegion::OCEANIA, "Australia & Pacific"},
        }};

        TimeScreen *screenOf(lv_event_t *e)
        {
            return static_cast<TimeScreen *>(lv_event_get_user_data(e));
        }

        void setIndex(lv_obj_t *obj, size_t index)
        {
            lv_obj_set_user_data(obj, reinterpret_cast<void *>(static_cast<uintptr_t>(index)));
        }

        size_t indexOf(lv_event_t *e)
        {
            auto *target = static_cast<lv_obj_t *>(lv_event_get_current_target(e));
            return static_cast<size_t>(reinterpret_cast<uintptr_t>(lv_obj_get_user_data(target)));
        }
    } // namespace

    void TimeScreen::create(lv_obj_t *parent, const HmiState &state, time_t now, const TimeScreenCallbacks &callbacks,
                            ViewMode firstView)
    {
        reset();
        mParent = parent;
        mState = state;
        mCallbacks = callbacks;
        mPreserveModalFocus = false;
        mNow = (now >= FIRST_USABLE_TIME) ? now : DEFAULT_TIME;
        show(firstView);
    }

    void TimeScreen::updateState(const HmiState &state, bool preserveModalFocus)
    {
        mState = state;
        mPreserveModalFocus = preserveModalFocus;
        if (mRoot == nullptr)
        {
            return;
        }
        if (mViewMode == ViewMode::MENU)
        {
            refreshMenuLabels();
        }
        else if (mViewMode == ViewMode::PHONE_ZONE && !(mState.pump.waitingPhoneZone == mShownPhoneZone))
        {
            goBack(); // Answered elsewhere, or the phone moved on: then the main screen asks again
        }
        else if ((mViewMode == ViewMode::DATE_TIME || mViewMode == ViewMode::WHICH_HOUR) &&
                 !mState.pump.timeZone.isSameZone(mShownZone))
        {
            show(ViewMode::DATE_TIME);
            showProblem("Zone changed, check time");
        }
    }

    void TimeScreen::reset()
    {
        mParent = nullptr;
        mRoot = nullptr;
        forgetWidgets();
    }

    void TimeScreen::forgetWidgets()
    {
        mTitle = nullptr;
        mZoneLabel = nullptr;
        mConfirmLabel = nullptr;
        mYearSpin = nullptr;
        mMonthSpin = nullptr;
        mDaySpin = nullptr;
        mHourSpin = nullptr;
        mMinSpin = nullptr;
    }

    void TimeScreen::show(ViewMode view)
    {
        if (mParent == nullptr)
        {
            return;
        }
        mViewMode = view;
        if (mRoot == nullptr)
        {
            mRoot = lv_obj_create(mParent);
            lv_obj_set_size(mRoot, DISPLAY_WIDTH, DISPLAY_HEIGHT);
            lv_obj_set_style_bg_color(mRoot, colorBg(), LV_PART_MAIN);
            lv_obj_set_style_bg_opa(mRoot, LV_OPA_COVER, LV_PART_MAIN);
            lv_obj_set_style_border_width(mRoot, 0, LV_PART_MAIN);
            lv_obj_set_style_radius(mRoot, 0, LV_PART_MAIN);
            lv_obj_set_style_pad_all(mRoot, 2, LV_PART_MAIN);
            lv_obj_set_style_pad_gap(mRoot, 2, LV_PART_MAIN);
            lv_obj_set_flex_flow(mRoot, LV_FLEX_FLOW_COLUMN);
            lv_obj_set_scrollable(mRoot, false);
        }
        else
        {
            lv_obj_clean(mRoot);
        }
        forgetWidgets();
        if (!mPreserveModalFocus && lv_group_get_default() != nullptr)
        {
            lv_group_set_editing(lv_group_get_default(), false);
        }

        switch (view)
        {
        case ViewMode::REGION:
            buildRegionView();
            break;
        case ViewMode::PLACE:
            buildPlaceView();
            break;
        case ViewMode::OFFSET:
            buildOffsetView();
            break;
        case ViewMode::DATE_TIME:
            buildDateTimeView();
            break;
        case ViewMode::WHICH_HOUR:
            buildWhichHourView();
            break;
        case ViewMode::PHONE_ZONE:
            buildPhoneZoneView();
            break;
        case ViewMode::MENU:
        default:
            buildMenuView();
            break;
        }
    }

    void TimeScreen::goBack()
    {
        switch (mViewMode)
        {
        case ViewMode::PLACE:
        case ViewMode::OFFSET:
            show(ViewMode::REGION);
            break;
        case ViewMode::REGION:
        case ViewMode::DATE_TIME:
            show(ViewMode::MENU);
            break;
        case ViewMode::WHICH_HOUR:
            show(ViewMode::DATE_TIME);
            break;
        case ViewMode::MENU:
        case ViewMode::PHONE_ZONE:
        default:
            if (mCallbacks.onClose != nullptr)
            {
                mCallbacks.onClose(mCallbacks.userData);
            }
            break;
        }
    }

    void TimeScreen::focus(lv_obj_t *obj) const
    {
        if (!mPreserveModalFocus && obj != nullptr)
        {
            lv_group_focus_obj(obj);
        }
    }

    void TimeScreen::showProblem(const char *text) const
    {
        if (mTitle != nullptr)
        {
            lv_label_set_text(mTitle, text);
            lv_obj_set_style_text_color(mTitle, colorAmber(), LV_PART_MAIN);
        }
    }

    void TimeScreen::buildMenuView()
    {
        createSettingsHeader(mRoot, this, "Time & Time Zone", [](lv_event_t *e) { screenOf(e)->goBack(); }, &mTitle);
        lv_obj_t *list = createScrollList(mRoot);
        lv_obj_t *zoneRow = addSettingsRow(
            list, this, "Time zone", "", [](lv_event_t *e) { screenOf(e)->show(ViewMode::REGION); }, &mZoneLabel);
        addSettingsRow(list, this, "Set Date & Time", LV_SYMBOL_RIGHT, [](lv_event_t *e) {
            // Local time means nothing without a time zone
            TimeScreen *self = screenOf(e);
            self->show(self->mState.pump.timeZone.isValid() ? ViewMode::DATE_TIME : ViewMode::REGION);
        });
        addSettingsRow(
            list, this, "Zone from phone", "",
            [](lv_event_t *e) {
                TimeScreen *self = screenOf(e);
                if (self->mCallbacks.onSetConfirmPhoneZone != nullptr)
                {
                    self->mCallbacks.onSetConfirmPhoneZone(self->mCallbacks.userData,
                                                           !self->mState.pump.timeZone.confirmPhoneZone);
                }
            },
            &mConfirmLabel);
        refreshMenuLabels();
        focus(zoneRow);
    }

    void TimeScreen::refreshMenuLabels()
    {
        if (mZoneLabel == nullptr || mConfirmLabel == nullptr)
        {
            return;
        }
        char text[32];
        formatTimeZone(mState.pump.timeZone, text, sizeof(text));
        lv_label_set_text(mZoneLabel, text);
        lv_label_set_text(mConfirmLabel, mState.pump.timeZone.confirmPhoneZone ? ASK_FIRST : AUTOMATIC);
    }

    void TimeScreen::buildRegionView()
    {
        createSettingsHeader(mRoot, this, "Time zone: region", [](lv_event_t *e) { screenOf(e)->goBack(); }, &mTitle);
        lv_obj_t *list = createScrollList(mRoot);
        lv_obj_t *first = nullptr;
        for (const Region &region : REGIONS)
        {
            lv_obj_t *row = addSettingsRow(list, this, region.label, LV_SYMBOL_RIGHT, [](lv_event_t *e) {
                TimeScreen *self = screenOf(e);
                self->mRegion = static_cast<TimeZoneRegion>(indexOf(e));
                self->show(ViewMode::PLACE);
            });
            setIndex(row, static_cast<size_t>(region.region));
            first = (first == nullptr) ? row : first;
        }
        addSettingsRow(list, this, "Other", "UTC offset", [](lv_event_t *e) { screenOf(e)->show(ViewMode::OFFSET); });
        focus(first);
    }

    lv_obj_t *TimeScreen::addPlaceRow(lv_obj_t *list, size_t index)
    {
        const TimeZonePlace &place = TIME_ZONE_PLACES[index];
        char offset[16];
        formatUtcOffset(local_time::offsetSeconds(place.zone, mNow) / SECONDS_PER_MINUTE, offset, sizeof(offset));
        lv_obj_t *row = addSettingsRow(list, this, place.label, offset,
                                       [](lv_event_t *e) { screenOf(e)->choosePlace(indexOf(e)); });
        setIndex(row, index);
        return row;
    }

    void TimeScreen::buildPlaceView()
    {
        createSettingsHeader(
            mRoot, this, "Choose a city in your zone", [](lv_event_t *e) { screenOf(e)->goBack(); }, &mTitle);
        lv_obj_t *list = createScrollList(mRoot);
        lv_obj_t *focused = nullptr;
        const TimeZoneSetting &current = mState.pump.timeZone;
        for (size_t i = 0U; i < TIME_ZONE_PLACES.size(); ++i)
        {
            if (TIME_ZONE_PLACES[i].region != mRegion)
            {
                continue;
            }
            lv_obj_t *row = addPlaceRow(list, i);
            const bool isCurrent = current.source == TimeZoneSource::PLACE && current.placeIndex == i;
            focused = (focused == nullptr || isCurrent) ? row : focused;
        }
        focus(focused);
    }

    void TimeScreen::buildPhoneZoneView()
    {
        mShownPhoneZone = mState.pump.waitingPhoneZone;
        const auto &waiting = mShownPhoneZone;
        const int32_t minutes = waiting.has_value() ? waiting->totalMinutes() : 0;
        char offset[16];
        formatUtcOffset(minutes, offset, sizeof(offset));
        char title[32];
        snprintf(title, sizeof(title), "Phone's zone: %s", offset);
        createSettingsHeader(mRoot, this, title, [](lv_event_t *e) { screenOf(e)->goBack(); }, &mTitle);

        lv_obj_t *list = createScrollList(mRoot);
        lv_obj_t *first = nullptr;
        for (size_t i = 0U; waiting.has_value() && i < TIME_ZONE_PLACES.size(); ++i)
        {
            const TimeZone &zone = TIME_ZONE_PLACES[i].zone;
            if (zone.standardOffsetMinutes == waiting->standardOffsetMinutes &&
                local_time::offsetSeconds(zone, mNow) == minutes * SECONDS_PER_MINUTE)
            {
                lv_obj_t *row = addPlaceRow(list, i);
                first = (first == nullptr) ? row : first;
            }
        }
        lv_obj_t *follow = addSettingsRow(list, this, "Other: follow phone", offset, [](lv_event_t *e) {
            TimeScreen *self = screenOf(e);
            if (self->mShownPhoneZone.has_value())
            {
                TimeZoneSetting setting{};
                setting.source = TimeZoneSource::PHONE;
                setting.offsets = *self->mShownPhoneZone;
                self->chooseZone(setting);
            }
        });
        focus((first != nullptr) ? first : follow);
    }

    void TimeScreen::choosePlace(size_t index)
    {
        if (index >= TIME_ZONE_PLACES.size())
        {
            return;
        }
        TimeZoneSetting setting{};
        setting.source = TimeZoneSource::PLACE;
        setting.placeIndex = static_cast<uint8_t>(index);
        chooseZone(setting);
    }

    void TimeScreen::chooseZone(const TimeZoneSetting &setting)
    {
        if (mCallbacks.onSetTimeZone != nullptr)
        {
            mCallbacks.onSetTimeZone(mCallbacks.userData, setting);
        }
        if (mViewMode == ViewMode::PHONE_ZONE)
        {
            goBack();
        }
        else
        {
            show(ViewMode::MENU);
        }
    }

    lv_obj_t *TimeScreen::createFieldRow()
    {
        lv_obj_t *row = lv_obj_create(mRoot);
        lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_grow(row, 1);
        lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_border_width(row, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_hor(row, 2, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(row, 2, LV_PART_MAIN);
        lv_obj_set_style_pad_gap(row, 3, LV_PART_MAIN);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_scrollable(row, false);
        return row;
    }

    lv_obj_t *TimeScreen::addField(lv_obj_t *row, int32_t min, int32_t max, uint32_t digits, int32_t value,
                                   int32_t widthPx)
    {
        lv_obj_t *field = lv_spinbox_create(row);
        lv_spinbox_set_range(field, min, max);
        lv_spinbox_set_digit_format(field, digits, 0);
        lv_spinbox_set_rollover(field, false);
        lv_spinbox_set_value(field, value);
        lv_spinbox_set_cursor_pos(field, 0);
        styleCompactSpinbox(field, widthPx);
        return field;
    }

    lv_obj_t *TimeScreen::addSetButton(lv_obj_t *row, lv_event_cb_t clickCb)
    {
        lv_obj_t *button = lv_button_create(row);
        styleActionButton(button, false);
        lv_obj_set_style_pad_hor(button, 6, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(button, 3, LV_PART_MAIN);
        lv_label_set_text(lv_label_create(button), "Set");
        lv_obj_add_event_cb(button, clickCb, LV_EVENT_CLICKED, this);
        return button;
    }

    void TimeScreen::buildOffsetView()
    {
        createSettingsHeader(
            mRoot, this, "Hours and minutes from UTC", [](lv_event_t *e) { screenOf(e)->goBack(); }, &mTitle);
        const TimeZoneSetting &current = mState.pump.timeZone;
        const int32_t minutes = local_time::offsetSeconds(current.zone(), mNow) / SECONDS_PER_MINUTE;
        lv_obj_t *row = createFieldRow();
        addSeparatorLabel(row, "UTC");
        mHourSpin = addField(row, -12, 14, 2U, minutes / MINUTES_PER_HOUR, 40);
        addSeparatorLabel(row, ":");
        mMinSpin = addField(row, 0, 45, 2U, std::abs(minutes) % MINUTES_PER_HOUR, 28);
        lv_spinbox_set_step(mMinSpin, TimeZone::OFFSET_STEP_MINUTES);
        addSetButton(row, [](lv_event_t *e) { screenOf(e)->onOffsetEntered(); });
        focus(mHourSpin);
    }

    void TimeScreen::onOffsetEntered()
    {
        if (mHourSpin == nullptr || mMinSpin == nullptr)
        {
            return;
        }
        const int32_t hours = lv_spinbox_get_value(mHourSpin);
        const int32_t minutes = lv_spinbox_get_value(mMinSpin);
        const int32_t total = hours * MINUTES_PER_HOUR + ((hours < 0) ? -minutes : minutes);
        TimeZoneSetting setting{};
        setting.source = TimeZoneSource::OTHER;
        setting.offsets.standardOffsetMinutes = static_cast<int16_t>(total);
        if (!setting.isValid())
        {
            showProblem("This offset does not exist");
            return;
        }
        chooseZone(setting);
    }

    void TimeScreen::buildDateTimeView()
    {
        createSettingsHeader(mRoot, this, "Local date & time", [](lv_event_t *e) { screenOf(e)->goBack(); }, &mTitle);
        mShownZone = mState.pump.timeZone;
        const CivilTime local = local_time::fromUtc(mShownZone.zone(), mNow);
        lv_obj_t *row = createFieldRow();
        buildDateFields(row, local);
        addSeparatorLabel(row, " ");
        mHourSpin = addField(row, 0, 23, 2U, local.hour, 28);
        addSeparatorLabel(row, ":");
        mMinSpin = addField(row, 0, 59, 2U, local.minute, 28);
        addSetButton(row, [](lv_event_t *e) { screenOf(e)->onDateTimeEntered(); });
        focus(mYearSpin);
    }

    void TimeScreen::buildDateFields(lv_obj_t *row, const CivilTime &local)
    {
        const lv_event_cb_t onMonthChanged = [](lv_event_t *e) { screenOf(e)->clampDay(); };
        mYearSpin = addField(row, MIN_YEAR, MAX_YEAR, 4U, local.year, 46);
        addSeparatorLabel(row, "-");
        mMonthSpin = addField(row, 1, 12, 2U, local.month, 28);
        addSeparatorLabel(row, "-");
        mDaySpin = addField(row, 1, local_time::daysInMonth(local.year, local.month), 2U, local.day, 28);
        lv_obj_add_event_cb(mYearSpin, onMonthChanged, LV_EVENT_VALUE_CHANGED, this);
        lv_obj_add_event_cb(mMonthSpin, onMonthChanged, LV_EVENT_VALUE_CHANGED, this);
    }

    void TimeScreen::clampDay()
    {
        if (mYearSpin == nullptr || mMonthSpin == nullptr || mDaySpin == nullptr)
        {
            return;
        }
        const int32_t maxDay = local_time::daysInMonth(lv_spinbox_get_value(mYearSpin),
                                                       static_cast<uint8_t>(lv_spinbox_get_value(mMonthSpin)));
        lv_spinbox_set_range(mDaySpin, 1, maxDay);
        lv_spinbox_set_value(mDaySpin, std::min(lv_spinbox_get_value(mDaySpin), maxDay));
    }

    void TimeScreen::onDateTimeEntered()
    {
        if (mYearSpin == nullptr || mMonthSpin == nullptr || mDaySpin == nullptr || mHourSpin == nullptr ||
            mMinSpin == nullptr)
        {
            return;
        }
        CivilTime local{};
        local.year = lv_spinbox_get_value(mYearSpin);
        local.month = static_cast<uint8_t>(lv_spinbox_get_value(mMonthSpin));
        local.day = static_cast<uint8_t>(lv_spinbox_get_value(mDaySpin));
        local.hour = static_cast<uint8_t>(lv_spinbox_get_value(mHourSpin));
        local.minute = static_cast<uint8_t>(lv_spinbox_get_value(mMinSpin));
        mMatches = local_time::toUtc(mShownZone.zone(), local);
        if (mMatches.count == 0U)
        {
            showProblem("Skipped: summer time starts");
        }
        else if (mMatches.count == 1U)
        {
            setDateTime(mMatches.first);
        }
        else
        {
            show(ViewMode::WHICH_HOUR);
        }
    }

    void TimeScreen::buildWhichHourView()
    {
        const TimeZone zone = mShownZone.zone();
        const CivilTime local = local_time::fromUtc(zone, mMatches.first);
        char text[32];
        snprintf(text, sizeof(text), "%02u:%02u comes twice", static_cast<unsigned>(local.hour),
                 static_cast<unsigned>(local.minute));
        createSettingsHeader(mRoot, this, text, [](lv_event_t *e) { screenOf(e)->goBack(); }, &mTitle);
        lv_obj_t *list = createScrollList(mRoot);
        formatUtcOffset(local_time::offsetSeconds(zone, mMatches.first) / SECONDS_PER_MINUTE, text, sizeof(text));
        lv_obj_t *first = addSettingsRow(list, this, "First (summer time)", text, [](lv_event_t *e) {
            TimeScreen *self = screenOf(e);
            self->setDateTime(self->mMatches.first);
        });
        formatUtcOffset(local_time::offsetSeconds(zone, mMatches.second) / SECONDS_PER_MINUTE, text, sizeof(text));
        addSettingsRow(list, this, "Second (winter time)", text, [](lv_event_t *e) {
            TimeScreen *self = screenOf(e);
            self->setDateTime(self->mMatches.second);
        });
        focus(first);
    }

    void TimeScreen::setDateTime(time_t utc)
    {
        mNow = utc;
        if (mCallbacks.onSetDateTime != nullptr)
        {
            mCallbacks.onSetDateTime(mCallbacks.userData, utc);
        }
        show(ViewMode::MENU);
    }
} // namespace hmi_ui
