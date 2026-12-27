#include "SettingsScreen.h"
#include "UiTheme.h"

#include <algorithm>
#include <cstdio>

namespace hmi_ui
{
    namespace
    {
        bool sSettingsStylesInit = false;
        lv_style_t sRowBtnStyle{};
        lv_style_t sRowBtnFocusStyle{};
        lv_style_t sRowBtnPressStyle{};
        lv_style_t sRowLeftStyle{};
        lv_style_t sRowRightStyle{};

        void ensureSettingsStyles()
        {
            if (sSettingsStylesInit)
            {
                return;
            }
            sSettingsStylesInit = true;

            lv_style_init(&sRowBtnStyle);
            lv_style_set_bg_opa(&sRowBtnStyle, LV_OPA_TRANSP);
            lv_style_set_shadow_opa(&sRowBtnStyle, LV_OPA_TRANSP);
            lv_style_set_border_width(&sRowBtnStyle, 0);
            lv_style_set_radius(&sRowBtnStyle, 4);
            lv_style_set_text_color(&sRowBtnStyle, colorTextPrimary());
            lv_style_set_pad_hor(&sRowBtnStyle, 8);
            lv_style_set_pad_ver(&sRowBtnStyle, 3);
            lv_style_set_layout(&sRowBtnStyle, LV_LAYOUT_FLEX);
            lv_style_set_flex_flow(&sRowBtnStyle, LV_FLEX_FLOW_ROW);
            lv_style_set_flex_main_place(&sRowBtnStyle, LV_FLEX_ALIGN_SPACE_BETWEEN);
            lv_style_set_flex_cross_place(&sRowBtnStyle, LV_FLEX_ALIGN_CENTER);
            lv_style_set_flex_track_place(&sRowBtnStyle, LV_FLEX_ALIGN_CENTER);

            lv_style_init(&sRowBtnFocusStyle);
            lv_style_set_bg_opa(&sRowBtnFocusStyle, LV_OPA_40);
            lv_style_set_bg_color(&sRowBtnFocusStyle, colorAccent());
            lv_style_set_outline_width(&sRowBtnFocusStyle, 1);
            lv_style_set_outline_color(&sRowBtnFocusStyle, colorCyan());
            lv_style_set_outline_pad(&sRowBtnFocusStyle, 0);

            lv_style_init(&sRowBtnPressStyle);
            lv_style_set_bg_opa(&sRowBtnPressStyle, LV_OPA_70);
            lv_style_set_bg_color(&sRowBtnPressStyle, colorAccent());

            lv_style_init(&sRowLeftStyle);
            lv_style_set_text_font(&sRowLeftStyle, fontSm());

            lv_style_init(&sRowRightStyle);
            lv_style_set_text_font(&sRowRightStyle, fontSm());
            lv_style_set_text_color(&sRowRightStyle, colorViolet());
        }

        void styleCompactSpinbox(lv_obj_t *spinbox, int32_t widthPx)
        {
            lv_obj_set_width(spinbox, widthPx);
            lv_obj_set_style_bg_color(spinbox, colorSurface(), LV_PART_MAIN);
            lv_obj_set_style_bg_opa(spinbox, LV_OPA_COVER, LV_PART_MAIN);
            lv_obj_set_style_border_width(spinbox, 1, LV_PART_MAIN);
            lv_obj_set_style_border_color(spinbox, colorDivider(), LV_PART_MAIN);
            lv_obj_set_style_border_color(spinbox, colorViolet(), LV_PART_MAIN | LV_STATE_FOCUSED);
            lv_obj_set_style_border_color(spinbox, colorCyan(), LV_PART_MAIN | LV_STATE_EDITED);
            lv_obj_set_style_radius(spinbox, 3, LV_PART_MAIN);
            lv_obj_set_style_pad_ver(spinbox, 2, LV_PART_MAIN);
            lv_obj_set_style_pad_hor(spinbox, 3, LV_PART_MAIN);
            lv_obj_set_style_text_font(spinbox, fontSm(), LV_PART_MAIN);
            lv_obj_set_style_text_color(spinbox, colorTextPrimary(), LV_PART_MAIN);
            lv_obj_set_style_bg_color(spinbox, colorViolet(), LV_PART_CURSOR);
            lv_obj_set_style_bg_opa(spinbox, LV_OPA_COVER, LV_PART_CURSOR);
            lv_obj_set_style_text_color(spinbox, colorBg(), LV_PART_CURSOR);
        }

        lv_obj_t *createScrollList(lv_obj_t *root)
        {
            lv_obj_t *list = lv_obj_create(root);
            lv_obj_set_width(list, lv_pct(100));
            lv_obj_set_flex_grow(list, 1);
            lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, LV_PART_MAIN);
            lv_obj_set_style_border_width(list, 0, LV_PART_MAIN);
            lv_obj_set_style_pad_all(list, 0, LV_PART_MAIN);
            lv_obj_set_style_pad_gap(list, 2, LV_PART_MAIN);
            lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
            lv_obj_set_scroll_dir(list, LV_DIR_VER);
            return list;
        }

        void addSeparatorLabel(lv_obj_t *parent, const char *text)
        {
            lv_obj_t *lbl = lv_label_create(parent);
            lv_label_set_text(lbl, text);
            lv_obj_set_style_text_font(lbl, fontSm(), LV_PART_MAIN);
            lv_obj_set_style_text_color(lbl, colorTextMuted(), LV_PART_MAIN);
        }
    } // namespace

    int SettingsScreen::daysInMonth(int year, int month)
    {
        static constexpr int DAYS[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
        const int clampedMonth = std::clamp(month, 1, 12);
        if (clampedMonth == 2)
        {
            const bool leap = ((year % 4 == 0) && (year % 100 != 0)) || (year % 400 == 0);
            return leap ? 29 : 28;
        }
        return DAYS[clampedMonth - 1];
    }

    time_t SettingsScreen::civilToUnixUtc(int year, int month, int day, int hour, int minute)
    {
        const int y = std::clamp(year, 2024, 2099);
        const int m = std::clamp(month, 1, 12);
        const int d = std::clamp(day, 1, daysInMonth(y, m));
        const int h = std::clamp(hour, 0, 23);
        const int mi = std::clamp(minute, 0, 59);

        // Howard Hinnant civil-from-days inverse (exact proleptic Gregorian days since 1970-01-01)
        const int64_t adjYear = static_cast<int64_t>(y) - (m <= 2 ? 1 : 0);
        const int64_t era = (adjYear >= 0 ? adjYear : adjYear - 399) / 400;
        const int64_t yoe = adjYear - era * 400;
        const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
        const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
        const int64_t days = era * 146097 + doe - 719468;

        return static_cast<time_t>(days * 86400 + static_cast<int64_t>(h) * 3600 + static_cast<int64_t>(mi) * 60);
    }

    void SettingsScreen::seedDateTime(time_t now)
    {
        constexpr time_t MIN_SEED = 1704067200;                        // 2024-01-01 00:00:00 UTC
        const time_t effective = (now >= MIN_SEED) ? now : 1767268800; // 2026-01-01 12:00:00 UTC
        struct tm utc{};
        if (gmtime_r(&effective, &utc) != nullptr)
        {
            mDraftYear = std::clamp(utc.tm_year + 1900, 2024, 2099);
            mDraftMonth = std::clamp(utc.tm_mon + 1, 1, 12);
            mDraftDay = std::clamp(utc.tm_mday, 1, daysInMonth(mDraftYear, mDraftMonth));
            mDraftHour = std::clamp(utc.tm_hour, 0, 23);
            mDraftMinute = std::clamp(utc.tm_min, 0, 59);
        }
    }

    void SettingsScreen::create(lv_obj_t *parent, const HmiState &state, time_t now,
                                const SettingsScreenCallbacks &callbacks)
    {
        ensureSettingsStyles();
        mParent = parent;
        mState = state;
        mCallbacks = callbacks;
        mPreserveModalFocus = false;
        mViewMode = ViewMode::MENU;
        seedDateTime(now);
        rebuildView();
    }

    void SettingsScreen::updateState(const HmiState &state, bool preserveModalFocus)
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
        else if (mViewMode == ViewMode::USB_DFU_STATUS)
        {
            refreshDfuStatusLabels();
        }
    }

    void SettingsScreen::reset()
    {
        mParent = nullptr;
        mRoot = nullptr;
        mChimeValueLabel = nullptr;
        mTimeoutValueLabel = nullptr;
        mDfuStatusTitle = nullptr;
        mDfuStatusDetail = nullptr;
        mDfuRetryBtn = nullptr;
        mYearSpin = nullptr;
        mMonthSpin = nullptr;
        mDaySpin = nullptr;
        mHourSpin = nullptr;
        mMinSpin = nullptr;
        mPrimaryBtn = nullptr;
    }

    void SettingsScreen::rebuildView()
    {
        if (mParent == nullptr)
        {
            return;
        }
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

        mChimeValueLabel = nullptr;
        mTimeoutValueLabel = nullptr;
        mDfuStatusTitle = nullptr;
        mDfuStatusDetail = nullptr;
        mDfuRetryBtn = nullptr;
        mYearSpin = nullptr;
        mMonthSpin = nullptr;
        mDaySpin = nullptr;
        mHourSpin = nullptr;
        mMinSpin = nullptr;
        mPrimaryBtn = nullptr;

        if (!mPreserveModalFocus && lv_group_get_default() != nullptr)
        {
            lv_group_set_editing(lv_group_get_default(), false);
        }

        switch (mViewMode)
        {
        case ViewMode::MENU:
            buildMenuView();
            break;
        case ViewMode::DATE_TIME:
            buildDateTimeView();
            break;
        case ViewMode::USB_DFU_CONFIRM:
            buildUsbDfuConfirmView();
            break;
        case ViewMode::USB_DFU_STATUS:
            buildUsbDfuStatusView();
            break;
        case ViewMode::DISPLAY_TIMEOUT:
            buildDisplayTimeoutView();
            break;
        }
    }

    lv_obj_t *SettingsScreen::createHeader(const char *title, lv_event_cb_t backCb)
    {
        lv_obj_t *header = lv_obj_create(mRoot);
        lv_obj_set_size(header, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(header, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_border_width(header, 1, LV_PART_MAIN);
        lv_obj_set_style_border_side(header, LV_BORDER_SIDE_BOTTOM, LV_PART_MAIN);
        lv_obj_set_style_border_color(header, colorDivider(), LV_PART_MAIN);
        lv_obj_set_style_radius(header, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_hor(header, 4, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(header, 1, LV_PART_MAIN);
        lv_obj_set_style_pad_gap(header, 6, LV_PART_MAIN);
        lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(header, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_scrollable(header, false);

        lv_obj_t *backBtn = lv_button_create(header);
        styleFlatMenuButton(backBtn);
        lv_obj_set_style_pad_hor(backBtn, 6, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(backBtn, 1, LV_PART_MAIN);
        lv_label_set_text(lv_label_create(backBtn), LV_SYMBOL_LEFT);
        lv_obj_add_event_cb(backBtn, backCb, LV_EVENT_CLICKED, this);

        lv_obj_t *titleLabel = lv_label_create(header);
        lv_label_set_text(titleLabel, title);
        lv_obj_set_style_text_font(titleLabel, fontSm(), LV_PART_MAIN);
        lv_obj_set_style_text_color(titleLabel, colorViolet(), LV_PART_MAIN);
        return backBtn;
    }

    lv_obj_t *SettingsScreen::addRow(lv_obj_t *list, const char *leftText, const char *rightText, lv_event_cb_t clickCb,
                                     lv_obj_t **outRightLabel)
    {
        lv_obj_t *btn = lv_button_create(list);
        lv_obj_remove_style_all(btn);
        lv_obj_add_style(btn, &sRowBtnStyle, LV_PART_MAIN);
        lv_obj_add_style(btn, &sRowBtnFocusStyle, LV_PART_MAIN | LV_STATE_FOCUSED);
        lv_obj_add_style(btn, &sRowBtnPressStyle, LV_PART_MAIN | LV_STATE_PRESSED);
        lv_obj_set_size(btn, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_scroll_on_focus(btn, true);

        lv_obj_t *left = lv_label_create(btn);
        lv_obj_add_style(left, &sRowLeftStyle, LV_PART_MAIN);
        lv_label_set_text(left, leftText);

        lv_obj_t *right = lv_label_create(btn);
        lv_obj_add_style(right, &sRowRightStyle, LV_PART_MAIN);
        lv_label_set_text(right, rightText);
        if (outRightLabel != nullptr)
        {
            *outRightLabel = right;
        }

        lv_obj_add_event_cb(btn, clickCb, LV_EVENT_CLICKED, this);
        return btn;
    }

    void SettingsScreen::buildMenuView()
    {
        createHeader("Settings", [](lv_event_t *e) {
            auto *self = static_cast<SettingsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr && self->mCallbacks.onClose != nullptr)
            {
                self->mCallbacks.onClose(self->mCallbacks.userData);
            }
        });

        lv_obj_t *list = createScrollList(mRoot);

        lv_obj_t *dtRow = addRow(list, "Set Date & Time", LV_SYMBOL_RIGHT, [](lv_event_t *e) {
            auto *self = static_cast<SettingsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->mViewMode = ViewMode::DATE_TIME;
                self->rebuildView();
            }
        });

        addRow(list, "USB Update Mode", LV_SYMBOL_RIGHT, [](lv_event_t *e) {
            auto *self = static_cast<SettingsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->mViewMode = ViewMode::USB_DFU_CONFIRM;
                self->rebuildView();
            }
        });

        addRow(
            list, "Sounds", mState.hmiChimesMuted ? "Alarms only" : "All ON",
            [](lv_event_t *e) {
                auto *self = static_cast<SettingsScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->mState.hmiChimesMuted = !self->mState.hmiChimesMuted;
                    self->refreshMenuLabels();
                    if (self->mCallbacks.onSetHmiChimesMuted != nullptr)
                    {
                        self->mCallbacks.onSetHmiChimesMuted(self->mCallbacks.userData, self->mState.hmiChimesMuted);
                    }
                }
            },
            &mChimeValueLabel);

        char timeoutBuf[16];
        snprintf(timeoutBuf, sizeof(timeoutBuf), "%us", static_cast<unsigned>(mState.displayTimeoutSec));
        addRow(
            list, "Screen Timeout", timeoutBuf,
            [](lv_event_t *e) {
                auto *self = static_cast<SettingsScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->mViewMode = ViewMode::DISPLAY_TIMEOUT;
                    self->rebuildView();
                }
            },
            &mTimeoutValueLabel);

        if (!mPreserveModalFocus && dtRow != nullptr)
        {
            lv_group_focus_obj(dtRow);
        }
    }

    void SettingsScreen::refreshMenuLabels()
    {
        if (mChimeValueLabel != nullptr)
        {
            lv_label_set_text(mChimeValueLabel, mState.hmiChimesMuted ? "Alarms only" : "All ON");
        }
        if (mTimeoutValueLabel != nullptr)
        {
            char buf[16];
            snprintf(buf, sizeof(buf), "%us", static_cast<unsigned>(mState.displayTimeoutSec));
            lv_label_set_text(mTimeoutValueLabel, buf);
        }
    }

    void SettingsScreen::clampDaySpinbox()
    {
        if (mYearSpin == nullptr || mMonthSpin == nullptr || mDaySpin == nullptr)
        {
            return;
        }
        const int year = static_cast<int>(lv_spinbox_get_value(mYearSpin));
        const int month = static_cast<int>(lv_spinbox_get_value(mMonthSpin));
        const int maxDay = daysInMonth(year, month);
        lv_spinbox_set_range(mDaySpin, 1, maxDay);
        if (lv_spinbox_get_value(mDaySpin) > maxDay)
        {
            lv_spinbox_set_value(mDaySpin, maxDay);
        }
    }

    void SettingsScreen::buildDateTimeView()
    {
        createHeader("Date & Time (UTC)", [](lv_event_t *e) {
            auto *self = static_cast<SettingsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->mViewMode = ViewMode::MENU;
                self->rebuildView();
            }
        });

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

        auto onYearOrMonthChanged = [](lv_event_t *e) {
            auto *self = static_cast<SettingsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->clampDaySpinbox();
            }
        };

        mYearSpin = lv_spinbox_create(row);
        lv_spinbox_set_range(mYearSpin, 2024, 2099);
        lv_spinbox_set_digit_format(mYearSpin, 4, 0);
        lv_spinbox_set_rollover(mYearSpin, false);
        lv_spinbox_set_value(mYearSpin, mDraftYear);
        lv_spinbox_set_cursor_pos(mYearSpin, 0);
        styleCompactSpinbox(mYearSpin, 46);
        lv_obj_add_event_cb(mYearSpin, onYearOrMonthChanged, LV_EVENT_VALUE_CHANGED, this);

        addSeparatorLabel(row, "-");

        mMonthSpin = lv_spinbox_create(row);
        lv_spinbox_set_range(mMonthSpin, 1, 12);
        lv_spinbox_set_digit_format(mMonthSpin, 2, 0);
        lv_spinbox_set_rollover(mMonthSpin, false);
        lv_spinbox_set_value(mMonthSpin, mDraftMonth);
        lv_spinbox_set_cursor_pos(mMonthSpin, 0);
        styleCompactSpinbox(mMonthSpin, 28);
        lv_obj_add_event_cb(mMonthSpin, onYearOrMonthChanged, LV_EVENT_VALUE_CHANGED, this);

        addSeparatorLabel(row, "-");

        mDaySpin = lv_spinbox_create(row);
        lv_spinbox_set_range(mDaySpin, 1, daysInMonth(mDraftYear, mDraftMonth));
        lv_spinbox_set_digit_format(mDaySpin, 2, 0);
        lv_spinbox_set_rollover(mDaySpin, false);
        lv_spinbox_set_value(mDaySpin, mDraftDay);
        lv_spinbox_set_cursor_pos(mDaySpin, 0);
        styleCompactSpinbox(mDaySpin, 28);

        addSeparatorLabel(row, " ");

        mHourSpin = lv_spinbox_create(row);
        lv_spinbox_set_range(mHourSpin, 0, 23);
        lv_spinbox_set_digit_format(mHourSpin, 2, 0);
        lv_spinbox_set_rollover(mHourSpin, false);
        lv_spinbox_set_value(mHourSpin, mDraftHour);
        lv_spinbox_set_cursor_pos(mHourSpin, 0);
        styleCompactSpinbox(mHourSpin, 28);

        addSeparatorLabel(row, ":");

        mMinSpin = lv_spinbox_create(row);
        lv_spinbox_set_range(mMinSpin, 0, 59);
        lv_spinbox_set_digit_format(mMinSpin, 2, 0);
        lv_spinbox_set_rollover(mMinSpin, false);
        lv_spinbox_set_value(mMinSpin, mDraftMinute);
        lv_spinbox_set_cursor_pos(mMinSpin, 0);
        styleCompactSpinbox(mMinSpin, 28);

        mPrimaryBtn = lv_button_create(row);
        styleActionButton(mPrimaryBtn, false);
        lv_obj_set_style_pad_hor(mPrimaryBtn, 6, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(mPrimaryBtn, 3, LV_PART_MAIN);
        lv_label_set_text(lv_label_create(mPrimaryBtn), "Set");
        lv_obj_add_event_cb(
            mPrimaryBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<SettingsScreen *>(lv_event_get_user_data(e));
                if (self == nullptr || self->mYearSpin == nullptr)
                {
                    return;
                }
                self->mDraftYear = static_cast<int>(lv_spinbox_get_value(self->mYearSpin));
                self->mDraftMonth = static_cast<int>(lv_spinbox_get_value(self->mMonthSpin));
                self->mDraftDay = static_cast<int>(lv_spinbox_get_value(self->mDaySpin));
                self->mDraftHour = static_cast<int>(lv_spinbox_get_value(self->mHourSpin));
                self->mDraftMinute = static_cast<int>(lv_spinbox_get_value(self->mMinSpin));
                const time_t ts = civilToUnixUtc(self->mDraftYear, self->mDraftMonth, self->mDraftDay, self->mDraftHour,
                                                 self->mDraftMinute);
                if (self->mCallbacks.onSetDateTime != nullptr)
                {
                    self->mCallbacks.onSetDateTime(self->mCallbacks.userData, ts);
                }
                self->mViewMode = ViewMode::MENU;
                self->rebuildView();
            },
            LV_EVENT_CLICKED, this);

        if (!mPreserveModalFocus)
        {
            lv_group_focus_obj(mYearSpin);
        }
    }

    void SettingsScreen::buildUsbDfuConfirmView()
    {
        lv_obj_t *backBtn = createHeader("USB Update Mode", [](lv_event_t *e) {
            auto *self = static_cast<SettingsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->mViewMode = ViewMode::MENU;
                self->rebuildView();
            }
        });

        if (!mState.updateModeSupported)
        {
            lv_obj_t *title = lv_label_create(mRoot);
            lv_label_set_text(title, "Not supported");
            lv_obj_set_style_text_font(title, fontSm(), LV_PART_MAIN);
            lv_obj_set_style_text_color(title, colorAmber(), LV_PART_MAIN);
            lv_obj_set_style_pad_hor(title, 6, LV_PART_MAIN);

            lv_obj_t *detail = lv_label_create(mRoot);
            lv_label_set_text(detail, "USB DFU unavailable on target");
            lv_obj_set_style_text_font(detail, fontXs(), LV_PART_MAIN);
            lv_obj_set_style_text_color(detail, colorTextMuted(), LV_PART_MAIN);
            lv_obj_set_style_pad_hor(detail, 6, LV_PART_MAIN);

            mPrimaryBtn = backBtn;
            if (!mPreserveModalFocus && backBtn != nullptr)
            {
                lv_group_focus_obj(backBtn);
            }
            return;
        }

        const bool usbReady =
            mState.hasPumpState && mState.pump.usbConnected &&
            (mState.pump.activeMode == PumpActiveMode::IDLE || mState.pump.activeMode == PumpActiveMode::FAULT_LOCKOUT);
        lv_obj_t *info = lv_label_create(mRoot);
        lv_label_set_text(info, usbReady ? "USB-C connected. Start DFU?" : "Connect USB-C & stop delivery");
        lv_obj_set_style_text_font(info, fontXs(), LV_PART_MAIN);
        lv_obj_set_style_text_color(info, usbReady ? colorGreen() : colorAmber(), LV_PART_MAIN);
        lv_obj_set_style_pad_hor(info, 6, LV_PART_MAIN);

        lv_obj_t *btnRow = lv_obj_create(mRoot);
        lv_obj_set_size(btnRow, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_style_bg_opa(btnRow, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_border_width(btnRow, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_all(btnRow, 2, LV_PART_MAIN);
        lv_obj_set_style_pad_gap(btnRow, 10, LV_PART_MAIN);
        lv_obj_set_flex_flow(btnRow, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(btnRow, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_scrollable(btnRow, false);

        mPrimaryBtn = lv_button_create(btnRow);
        styleActionButton(mPrimaryBtn, false);
        lv_obj_set_style_pad_hor(mPrimaryBtn, 12, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(mPrimaryBtn, 3, LV_PART_MAIN);
        lv_label_set_text(lv_label_create(mPrimaryBtn), "Enter DFU");
        lv_obj_add_event_cb(
            mPrimaryBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<SettingsScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->mDfuRequestSeq = self->mState.updateModeSequence;
                    self->mViewMode = ViewMode::USB_DFU_STATUS;
                    self->rebuildView();
                    if (self->mCallbacks.onEnterUpdateMode != nullptr)
                    {
                        self->mCallbacks.onEnterUpdateMode(self->mCallbacks.userData);
                    }
                }
            },
            LV_EVENT_CLICKED, this);

        lv_obj_t *cancelBtn = lv_button_create(btnRow);
        styleActionButton(cancelBtn, false);
        lv_obj_set_style_pad_hor(cancelBtn, 12, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(cancelBtn, 3, LV_PART_MAIN);
        lv_label_set_text(lv_label_create(cancelBtn), "Cancel");
        lv_obj_add_event_cb(
            cancelBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<SettingsScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->mViewMode = ViewMode::MENU;
                    self->rebuildView();
                }
            },
            LV_EVENT_CLICKED, this);

        if (!mPreserveModalFocus)
        {
            lv_group_focus_obj(mPrimaryBtn);
        }
    }

    void SettingsScreen::buildUsbDfuStatusView()
    {
        lv_obj_t *backBtn = createHeader("USB Update Mode", [](lv_event_t *e) {
            auto *self = static_cast<SettingsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->mViewMode = ViewMode::MENU;
                self->rebuildView();
            }
        });

        lv_obj_t *body = lv_obj_create(mRoot);
        lv_obj_set_size(body, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_grow(body, 1);
        lv_obj_set_style_bg_opa(body, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_border_width(body, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_hor(body, 6, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(body, 2, LV_PART_MAIN);
        lv_obj_set_style_pad_gap(body, 6, LV_PART_MAIN);
        lv_obj_set_flex_flow(body, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(body, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_scrollable(body, false);

        lv_obj_t *textCol = lv_obj_create(body);
        lv_obj_set_size(textCol, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_flex_grow(textCol, 1);
        lv_obj_set_style_bg_opa(textCol, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_border_width(textCol, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_all(textCol, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_gap(textCol, 1, LV_PART_MAIN);
        lv_obj_set_flex_flow(textCol, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_scrollable(textCol, false);

        mDfuStatusTitle = lv_label_create(textCol);
        lv_obj_set_style_text_font(mDfuStatusTitle, fontSm(), LV_PART_MAIN);

        mDfuStatusDetail = lv_label_create(textCol);
        lv_obj_set_style_text_font(mDfuStatusDetail, fontXs(), LV_PART_MAIN);
        lv_obj_set_style_text_color(mDfuStatusDetail, colorTextMuted(), LV_PART_MAIN);

        mDfuRetryBtn = lv_button_create(body);
        styleActionButton(mDfuRetryBtn, false);
        lv_obj_set_style_pad_hor(mDfuRetryBtn, 10, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(mDfuRetryBtn, 3, LV_PART_MAIN);
        lv_label_set_text(lv_label_create(mDfuRetryBtn), "Retry");
        lv_obj_add_event_cb(
            mDfuRetryBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<SettingsScreen *>(lv_event_get_user_data(e));
                if (self != nullptr && self->mCallbacks.onEnterUpdateMode != nullptr)
                {
                    self->mDfuRequestSeq = self->mState.updateModeSequence;
                    self->refreshDfuStatusLabels();
                    self->mCallbacks.onEnterUpdateMode(self->mCallbacks.userData);
                }
            },
            LV_EVENT_CLICKED, this);

        mPrimaryBtn = backBtn;
        refreshDfuStatusLabels();

        if (!mPreserveModalFocus && backBtn != nullptr)
        {
            lv_group_focus_obj(backBtn);
        }
    }

    void SettingsScreen::refreshDfuStatusLabels()
    {
        if (mDfuStatusTitle == nullptr || mDfuStatusDetail == nullptr || mDfuRetryBtn == nullptr)
        {
            return;
        }
        const bool hasResponse = (mState.updateModeSequence != mDfuRequestSeq) || mState.updateModeActive;
        if (!hasResponse)
        {
            lv_label_set_text(mDfuStatusTitle, "Starting USB Update...");
            lv_obj_set_style_text_color(mDfuStatusTitle, colorViolet(), LV_PART_MAIN);
            lv_label_set_text(mDfuStatusDetail, "Checking USB-C & pump");
            lv_obj_set_hidden(mDfuRetryBtn, true);
        }
        else if (mState.updateModeActive && mState.updateModeRejected)
        {
            lv_label_set_text(mDfuStatusTitle, "USB Stop Failed");
            lv_obj_set_style_text_color(mDfuStatusTitle, colorRed(), LV_PART_MAIN);
            lv_label_set_text(mDfuStatusDetail, "DFU may still be active");
            lv_obj_set_hidden(mDfuRetryBtn, true);
        }
        else if (mState.updateModeActive)
        {
            lv_label_set_text(mDfuStatusTitle, "USB Update Ready");
            lv_obj_set_style_text_color(mDfuStatusTitle, colorGreen(), LV_PART_MAIN);
            lv_label_set_text(mDfuStatusDetail, "Flash firmware via USB-C");
            lv_obj_set_hidden(mDfuRetryBtn, true);
        }
        else if (mState.updateModeRejected)
        {
            lv_label_set_text(mDfuStatusTitle, "Update Rejected");
            lv_obj_set_style_text_color(mDfuStatusTitle, colorRed(), LV_PART_MAIN);
            lv_label_set_text(mDfuStatusDetail, "Connect USB-C & stop delivery");
            lv_obj_set_hidden(mDfuRetryBtn, false);
        }
        else
        {
            lv_label_set_text(mDfuStatusTitle, "USB Update Ended");
            lv_obj_set_style_text_color(mDfuStatusTitle, colorAmber(), LV_PART_MAIN);
            lv_label_set_text(mDfuStatusDetail, "Transport disabled");
            lv_obj_set_hidden(mDfuRetryBtn, false);
        }
    }

    void SettingsScreen::buildDisplayTimeoutView()
    {
        createHeader("Screen Timeout", [](lv_event_t *e) {
            auto *self = static_cast<SettingsScreen *>(lv_event_get_user_data(e));
            if (self != nullptr)
            {
                self->mViewMode = ViewMode::MENU;
                self->rebuildView();
            }
        });

        lv_obj_t *list = createScrollList(mRoot);
        static constexpr uint16_t PRESETS[4] = {15U, 30U, 60U, 120U};
        lv_obj_t *focusBtn = nullptr;

        for (uint16_t sec : PRESETS)
        {
            char labelBuf[16];
            snprintf(labelBuf, sizeof(labelBuf), "%u sec", static_cast<unsigned>(sec));
            const bool active = (mState.displayTimeoutSec == sec);
            lv_obj_t *btn = addRow(list, labelBuf, active ? "Active" : "", [](lv_event_t *e) {
                auto *self = static_cast<SettingsScreen *>(lv_event_get_user_data(e));
                auto *target = static_cast<lv_obj_t *>(lv_event_get_target(e));
                if (self == nullptr || target == nullptr)
                {
                    return;
                }
                const auto chosenSec = static_cast<uint16_t>(reinterpret_cast<uintptr_t>(lv_obj_get_user_data(target)));
                self->mState.displayTimeoutSec = chosenSec;
                if (self->mCallbacks.onSetDisplayTimeout != nullptr)
                {
                    self->mCallbacks.onSetDisplayTimeout(self->mCallbacks.userData, chosenSec);
                }
                self->mViewMode = ViewMode::MENU;
                self->rebuildView();
            });
            lv_obj_set_user_data(btn, reinterpret_cast<void *>(static_cast<uintptr_t>(sec)));
            if (active || focusBtn == nullptr)
            {
                focusBtn = btn;
            }
        }

        if (!mPreserveModalFocus && focusBtn != nullptr)
        {
            lv_group_focus_obj(focusBtn);
        }
    }
} // namespace hmi_ui
