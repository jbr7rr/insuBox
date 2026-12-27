#include "BasalEditorScreen.h"
#include "UiTheme.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace hmi_ui
{
    namespace
    {
        bool sRowStylesInit = false;
        lv_style_t sRowBtnStyle{};
        lv_style_t sRowBtnFocusStyle{};
        lv_style_t sRowBtnPressStyle{};
        lv_style_t sRowLeftStyle{};
        lv_style_t sRowRightStyle{};

        void ensureRowStyles()
        {
            if (sRowStylesInit)
            {
                return;
            }
            sRowStylesInit = true;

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

        void styleBasalSpinbox(lv_obj_t *spinbox)
        {
            lv_obj_set_style_bg_color(spinbox, colorSurface(), LV_PART_MAIN);
            lv_obj_set_style_bg_opa(spinbox, LV_OPA_COVER, LV_PART_MAIN);
            lv_obj_set_style_border_width(spinbox, 2, LV_PART_MAIN);
            lv_obj_set_style_border_color(spinbox, colorDivider(), LV_PART_MAIN);
            lv_obj_set_style_border_color(spinbox, colorViolet(), LV_PART_MAIN | LV_STATE_FOCUSED);
            lv_obj_set_style_border_color(spinbox, colorCyan(), LV_PART_MAIN | LV_STATE_EDITED);
            lv_obj_set_style_radius(spinbox, 4, LV_PART_MAIN);
            lv_obj_set_style_pad_ver(spinbox, 3, LV_PART_MAIN);
            lv_obj_set_style_pad_hor(spinbox, 6, LV_PART_MAIN);
            lv_obj_set_style_text_font(spinbox, fontLg(), LV_PART_MAIN);
            lv_obj_set_style_text_color(spinbox, colorTextPrimary(), LV_PART_MAIN);
            lv_obj_set_style_bg_color(spinbox, colorViolet(), LV_PART_CURSOR);
            lv_obj_set_style_bg_opa(spinbox, LV_OPA_COVER, LV_PART_CURSOR);
            lv_obj_set_style_text_color(spinbox, colorBg(), LV_PART_CURSOR);
        }

        void styleHourRoller(lv_obj_t *roller)
        {
            lv_obj_set_style_bg_color(roller, colorSurface(), LV_PART_MAIN);
            lv_obj_set_style_bg_opa(roller, LV_OPA_COVER, LV_PART_MAIN);
            lv_obj_set_style_border_width(roller, 2, LV_PART_MAIN);
            lv_obj_set_style_border_color(roller, colorDivider(), LV_PART_MAIN);
            lv_obj_set_style_border_color(roller, colorViolet(), LV_PART_MAIN | LV_STATE_FOCUSED);
            lv_obj_set_style_border_color(roller, colorCyan(), LV_PART_MAIN | LV_STATE_EDITED);
            lv_obj_set_style_radius(roller, 4, LV_PART_MAIN);
            lv_obj_set_style_text_font(roller, fontSm(), LV_PART_MAIN);
            lv_obj_set_style_text_color(roller, colorTextPrimary(), LV_PART_MAIN);
            lv_obj_set_style_bg_opa(roller, LV_OPA_TRANSP, LV_PART_SELECTED);
            lv_obj_set_style_text_color(roller, colorTextPrimary(), LV_PART_SELECTED);
            lv_obj_set_style_text_color(roller, colorCyan(), LV_PART_SELECTED | LV_STATE_EDITED);
        }

        lv_obj_t *createListRow(lv_obj_t *list, const char *leftText, const char *rightText)
        {
            ensureRowStyles();
            lv_obj_t *btn = lv_button_create(list);
            lv_obj_remove_style_all(btn);
            lv_obj_add_style(btn, &sRowBtnStyle, LV_PART_MAIN);
            lv_obj_add_style(btn, &sRowBtnFocusStyle, LV_PART_MAIN | LV_STATE_FOCUSED);
            lv_obj_add_style(btn, &sRowBtnPressStyle, LV_PART_MAIN | LV_STATE_PRESSED);
            lv_obj_set_size(btn, lv_pct(100), LV_SIZE_CONTENT);
            lv_obj_set_scroll_on_focus(btn, true);

            lv_obj_t *leftLbl = lv_label_create(btn);
            lv_obj_add_style(leftLbl, &sRowLeftStyle, LV_PART_MAIN);
            lv_label_set_text(leftLbl, leftText);

            if (rightText != nullptr)
            {
                lv_obj_t *rightLbl = lv_label_create(btn);
                lv_obj_add_style(rightLbl, &sRowRightStyle, LV_PART_MAIN);
                lv_label_set_text(rightLbl, rightText);
            }
            return btn;
        }
    } // namespace

    int32_t BasalEditorScreen::resolveMaxRateCentiUph(const HmiState &state)
    {
        float maxRate = DEFAULT_MAX_BASAL_RATE_UPH;
        if (state.hasPumpState && std::isfinite(state.pump.safetyLimits.maxBasalRateUph) &&
            state.pump.safetyLimits.maxBasalRateUph > 0.0f)
        {
            maxRate = std::min(state.pump.safetyLimits.maxBasalRateUph, SafetyLimits::HARD_MAX_BASAL_RATE_UPH);
        }
        const int32_t centi = static_cast<int32_t>(std::floor((maxRate * 100.0f) + 0.5f));
        return std::max<int32_t>(1, centi);
    }

    uint8_t BasalEditorScreen::pageCount() const
    {
        const uint8_t count = mDraft.segmentCount();
        if (count == 0U)
        {
            return 1U;
        }
        return static_cast<uint8_t>((count + SEGMENTS_PER_PAGE - 1U) / SEGMENTS_PER_PAGE);
    }

    void BasalEditorScreen::create(lv_obj_t *parent, const HmiState &state, const BasalEditorCallbacks &callbacks)
    {
        reset();
        if (parent == nullptr)
        {
            return;
        }

        mParent = parent;
        mCallbacks = callbacks;
        mMaxRateCentiUph = resolveMaxRateCentiUph(state);
        mLiveProfile = state.hasPumpState ? state.pump.basalProfile : BasalProfile{};
        mDraft.loadFrom(mLiveProfile);
        mFocusedListIndex = 0U;
        mPageIndex = 0U;
        mViewMode = ViewMode::LIST;

        rebuildView();
    }

    void BasalEditorScreen::reset()
    {
        mParent = nullptr;
        mRoot = nullptr;
        mHourRoller = nullptr;
        mRateSpinbox = nullptr;
        mFooterLabel = nullptr;
        mPrimaryBtn = nullptr;
        mDeleteBtn = nullptr;
        mSecondaryBtn = nullptr;
        mAddBtn = nullptr;
        mSaveBtn = nullptr;
        mPrevPageBtn = nullptr;
        mNextPageBtn = nullptr;
    }

    void BasalEditorScreen::openAddSegment()
    {
        if (!isCreated() || mDraft.isReadOnly() || !mDraft.nextAvailableHour().has_value())
        {
            return;
        }
        mAddingSegment = true;
        mEditingIndex = mDraft.segmentCount();
        mViewMode = ViewMode::EDIT_SEGMENT;
        rebuildView();
    }

    void BasalEditorScreen::openEditSegment(uint8_t index)
    {
        if (!isCreated() || mDraft.isReadOnly() || index >= mDraft.segmentCount())
        {
            return;
        }
        mAddingSegment = false;
        mEditingIndex = index;
        mViewMode = ViewMode::EDIT_SEGMENT;
        rebuildView();
    }

    void BasalEditorScreen::openConfirmSave()
    {
        if (!isCreated() || mDraft.isReadOnly())
        {
            return;
        }
        mViewMode = ViewMode::CONFIRM_SAVE;
        rebuildView();
    }

    void BasalEditorScreen::rebuildView()
    {
        if (mParent == nullptr)
        {
            return;
        }

        mHourRoller = nullptr;
        mRateSpinbox = nullptr;
        mFooterLabel = nullptr;
        mPrimaryBtn = nullptr;
        mDeleteBtn = nullptr;
        mSecondaryBtn = nullptr;
        mAddBtn = nullptr;
        mSaveBtn = nullptr;
        mPrevPageBtn = nullptr;
        mNextPageBtn = nullptr;

        if (mRoot == nullptr)
        {
            mRoot = lv_obj_create(mParent);
            lv_obj_remove_style_all(mRoot);
            lv_obj_set_size(mRoot, DISPLAY_WIDTH, DISPLAY_HEIGHT);
            lv_obj_set_pos(mRoot, 0, 0);
            lv_obj_set_style_bg_color(mRoot, colorBg(), LV_PART_MAIN);
            lv_obj_set_style_bg_opa(mRoot, LV_OPA_COVER, LV_PART_MAIN);
            lv_obj_set_scrollable(mRoot, false);

            lv_obj_add_event_cb(
                mRoot,
                [](lv_event_t *e) {
                    auto *self = static_cast<BasalEditorScreen *>(lv_event_get_user_data(e));
                    if (self != nullptr && self->mRoot == lv_event_get_target(e))
                    {
                        self->reset();
                    }
                },
                LV_EVENT_DELETE, this);
        }
        else
        {
            // Keep mRoot at its original z-order so view transitions never rise above an open modal overlay.
            lv_obj_clean(mRoot);
            lv_obj_set_layout(mRoot, LV_LAYOUT_NONE);
            lv_obj_set_style_pad_all(mRoot, 0, LV_PART_MAIN);
            lv_obj_set_style_pad_gap(mRoot, 0, LV_PART_MAIN);
        }

        switch (mViewMode)
        {
        case ViewMode::LIST:
            buildListView();
            break;
        case ViewMode::EDIT_SEGMENT:
            buildEditSegmentView();
            break;
        case ViewMode::CONFIRM_SAVE:
            buildConfirmSaveView();
            break;
        }
    }

    void BasalEditorScreen::buildListHeader()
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
        lv_obj_set_flex_align(header, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_scrollable(header, false);

        lv_obj_t *leftHdr = lv_obj_create(header);
        lv_obj_remove_style_all(leftHdr);
        lv_obj_set_size(leftHdr, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(leftHdr, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(leftHdr, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_gap(leftHdr, 6, LV_PART_MAIN);

        lv_obj_t *backBtn = lv_button_create(leftHdr);
        styleFlatMenuButton(backBtn);
        lv_obj_set_style_pad_hor(backBtn, 6, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(backBtn, 1, LV_PART_MAIN);
        lv_label_set_text(lv_label_create(backBtn), LV_SYMBOL_LEFT);
        lv_obj_add_event_cb(
            backBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<BasalEditorScreen *>(lv_event_get_user_data(e));
                if (self != nullptr && self->mCallbacks.onClose != nullptr)
                {
                    self->mCallbacks.onClose(self->mCallbacks.userData);
                }
            },
            LV_EVENT_CLICKED, this);

        const uint8_t pages = pageCount();
        char titleBuf[24];
        if (pages > 1U)
        {
            snprintf(titleBuf, sizeof(titleBuf), "Basal (%u/%u)", static_cast<unsigned>(mPageIndex + 1U),
                     static_cast<unsigned>(pages));
        }
        else
        {
            snprintf(titleBuf, sizeof(titleBuf), "Basal Schedule");
        }
        lv_obj_t *titleLbl = lv_label_create(leftHdr);
        lv_label_set_text(titleLbl, titleBuf);
        lv_obj_set_style_text_font(titleLbl, fontXs(), LV_PART_MAIN);
        lv_obj_set_style_text_color(titleLbl, colorViolet(), LV_PART_MAIN);

        char tdbBuf[20];
        snprintf(tdbBuf, sizeof(tdbBuf), "TDB: %.1f U", static_cast<double>(mDraft.totalDailyBasalUnits()));
        lv_obj_t *tdbLbl = lv_label_create(header);
        lv_label_set_text(tdbLbl, tdbBuf);
        lv_obj_set_style_text_font(tdbLbl, fontXs(), LV_PART_MAIN);
        lv_obj_set_style_text_color(tdbLbl, colorTextMuted(), LV_PART_MAIN);
    }

    void BasalEditorScreen::buildListView()
    {
        const uint8_t pages = pageCount();
        if (mPageIndex >= pages)
        {
            mPageIndex = static_cast<uint8_t>(pages - 1U);
        }

        lv_obj_set_flex_flow(mRoot, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_all(mRoot, 2, LV_PART_MAIN);
        lv_obj_set_style_pad_gap(mRoot, 2, LV_PART_MAIN);

        buildListHeader();

        lv_obj_t *list = lv_obj_create(mRoot);
        lv_obj_set_width(list, lv_pct(100));
        lv_obj_set_flex_grow(list, 1);
        lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_border_width(list, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_all(list, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_gap(list, 2, LV_PART_MAIN);
        lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_scroll_dir(list, LV_DIR_VER);

        if (mDraft.isReadOnly())
        {
            lv_obj_t *infoLbl = lv_label_create(list);
            lv_label_set_text(infoLbl, "Sub-hour profile: edit in app");
            lv_obj_set_style_text_font(infoLbl, fontXs(), LV_PART_MAIN);
            lv_obj_set_style_text_color(infoLbl, colorAmber(), LV_PART_MAIN);
            lv_obj_set_style_pad_hor(infoLbl, 8, LV_PART_MAIN);
        }

        if (mPageIndex > 0U)
        {
            mPrevPageBtn = createListRow(list, "< Prev page", nullptr);
            lv_obj_add_event_cb(
                mPrevPageBtn,
                [](lv_event_t *e) {
                    auto *self = static_cast<BasalEditorScreen *>(lv_event_get_user_data(e));
                    if (self != nullptr && self->mPageIndex > 0U)
                    {
                        --self->mPageIndex;
                        self->mFocusedListIndex = static_cast<uint8_t>(self->mPageIndex * SEGMENTS_PER_PAGE);
                        self->rebuildView();
                    }
                },
                LV_EVENT_CLICKED, this);
        }

        const uint8_t startIdx = static_cast<uint8_t>(mPageIndex * SEGMENTS_PER_PAGE);
        const uint8_t endIdx =
            std::min<uint8_t>(mDraft.segmentCount(), static_cast<uint8_t>(startIdx + SEGMENTS_PER_PAGE));

        lv_obj_t *focusTarget = nullptr;
        for (uint8_t i = startIdx; i < endIdx; ++i)
        {
            const uint16_t startMin = mDraft.segmentStartMinute(i);
            const uint16_t endMin = mDraft.segmentEndMinute(i);
            char rangeBuf[16];
            char rateBuf[16];
            snprintf(rangeBuf, sizeof(rangeBuf), "%02u:%02u-%02u:%02u", static_cast<unsigned>(startMin / 60U),
                     static_cast<unsigned>(startMin % 60U), static_cast<unsigned>(endMin / 60U),
                     static_cast<unsigned>(endMin % 60U));
            snprintf(rateBuf, sizeof(rateBuf), "%.2f U/h", static_cast<double>(mDraft.segmentRateUph(i)));

            lv_obj_t *row = createListRow(list, rangeBuf, rateBuf);
            if (!mDraft.isReadOnly())
            {
                lv_obj_set_user_data(row, reinterpret_cast<void *>(static_cast<uintptr_t>(i)));
                lv_obj_add_event_cb(
                    row,
                    [](lv_event_t *e) {
                        auto *self = static_cast<BasalEditorScreen *>(lv_event_get_user_data(e));
                        auto *btn = static_cast<lv_obj_t *>(lv_event_get_target(e));
                        if (self != nullptr && btn != nullptr)
                        {
                            const auto idx =
                                static_cast<uint8_t>(reinterpret_cast<uintptr_t>(lv_obj_get_user_data(btn)));
                            self->openEditSegment(idx);
                        }
                    },
                    LV_EVENT_CLICKED, this);
            }

            if (i == mFocusedListIndex || focusTarget == nullptr)
            {
                focusTarget = row;
            }
        }

        if (endIdx < mDraft.segmentCount())
        {
            mNextPageBtn = createListRow(list, "Next page >", nullptr);
            lv_obj_add_event_cb(
                mNextPageBtn,
                [](lv_event_t *e) {
                    auto *self = static_cast<BasalEditorScreen *>(lv_event_get_user_data(e));
                    if (self != nullptr && (self->mPageIndex + 1U) < self->pageCount())
                    {
                        ++self->mPageIndex;
                        self->mFocusedListIndex = static_cast<uint8_t>(self->mPageIndex * SEGMENTS_PER_PAGE);
                        self->rebuildView();
                    }
                },
                LV_EVENT_CLICKED, this);
        }

        if (!mDraft.isReadOnly())
        {
            if (mDraft.segmentCount() < BasalScheduleDraft::MAX_SEGMENTS)
            {
                mAddBtn = createListRow(list, "+ Add segment", nullptr);
                lv_obj_add_event_cb(
                    mAddBtn,
                    [](lv_event_t *e) {
                        auto *self = static_cast<BasalEditorScreen *>(lv_event_get_user_data(e));
                        if (self != nullptr)
                        {
                            self->openAddSegment();
                        }
                    },
                    LV_EVENT_CLICKED, this);
            }

            const char *saveRight = mDraft.isDirty(mLiveProfile) ? "*" : nullptr;
            mSaveBtn = createListRow(list, "Save schedule", saveRight);
            lv_obj_add_event_cb(
                mSaveBtn,
                [](lv_event_t *e) {
                    auto *self = static_cast<BasalEditorScreen *>(lv_event_get_user_data(e));
                    if (self != nullptr)
                    {
                        self->openConfirmSave();
                    }
                },
                LV_EVENT_CLICKED, this);
        }

        lv_group_set_editing(lv_group_get_default(), false);
        if (focusTarget != nullptr)
        {
            lv_group_focus_obj(focusTarget);
        }
    }

    void BasalEditorScreen::populateAvailableHours(uint8_t currentHour)
    {
        mAvailableHourCount = 0U;
        mHourOptionsBuf[0] = '\0';
        size_t offset = 0U;
        const uint8_t ignoreIdx = mAddingSegment ? BasalScheduleDraft::MAX_SEGMENTS : mEditingIndex;

        for (uint8_t h = 1U; h < BasalScheduleDraft::HOURS_PER_DAY; ++h)
        {
            if (mDraft.hasStartHour(h, ignoreIdx))
            {
                continue;
            }
            mAvailableHours[mAvailableHourCount] = h;
            ++mAvailableHourCount;
        }

        for (uint8_t i = 0U; i < mAvailableHourCount; ++i)
        {
            const int written =
                snprintf(mHourOptionsBuf + offset, sizeof(mHourOptionsBuf) - offset, "%02u:00%s",
                         static_cast<unsigned>(mAvailableHours[i]), (i + 1U < mAvailableHourCount) ? "\n" : "");
            if (written <= 0 || static_cast<size_t>(written) >= (sizeof(mHourOptionsBuf) - offset))
            {
                break;
            }
            offset += static_cast<size_t>(written);
        }

        (void)currentHour;
    }

    void BasalEditorScreen::buildEditSegmentView()
    {
        const bool lockedStart = (!mAddingSegment && mEditingIndex == 0U);
        const bool canDelete = (!mAddingSegment && mEditingIndex > 0U && mDraft.segmentCount() > 1U);

        uint8_t initialHour = 0U;
        float initialRate = 0.0f;
        if (mAddingSegment)
        {
            initialHour = mDraft.nextAvailableHour().value_or(12U);
            initialRate = mDraft.segmentRateUph(static_cast<uint8_t>(mDraft.segmentCount() - 1U));
        }
        else
        {
            initialHour = mDraft.segmentStartHour(mEditingIndex);
            initialRate = mDraft.segmentRateUph(mEditingIndex);
        }

        lv_obj_t *title = lv_label_create(mRoot);
        lv_label_set_text(title, mAddingSegment ? "ADD SEGMENT" : (lockedStart ? "SEG 00:00 (FIXED)" : "EDIT SEGMENT"));
        lv_obj_set_style_text_font(title, fontXs(), LV_PART_MAIN);
        lv_obj_set_style_text_color(title, colorViolet(), LV_PART_MAIN);
        lv_obj_set_pos(title, 8, 4);

        if (lockedStart)
        {
            lv_obj_t *fixedBox = lv_obj_create(mRoot);
            lv_obj_remove_style_all(fixedBox);
            lv_obj_set_size(fixedBox, 68, 32);
            lv_obj_set_pos(fixedBox, 8, 20);
            lv_obj_set_style_bg_color(fixedBox, colorSurface(), LV_PART_MAIN);
            lv_obj_set_style_bg_opa(fixedBox, LV_OPA_COVER, LV_PART_MAIN);
            lv_obj_set_style_border_width(fixedBox, 1, LV_PART_MAIN);
            lv_obj_set_style_border_color(fixedBox, colorDivider(), LV_PART_MAIN);
            lv_obj_set_style_radius(fixedBox, 4, LV_PART_MAIN);
            lv_obj_t *lbl = lv_label_create(fixedBox);
            lv_label_set_text(lbl, "00:00");
            lv_obj_set_style_text_font(lbl, fontSm(), LV_PART_MAIN);
            lv_obj_set_style_text_color(lbl, colorTextMuted(), LV_PART_MAIN);
            lv_obj_center(lbl);
        }
        else
        {
            populateAvailableHours(initialHour);
            mHourRoller = lv_roller_create(mRoot);
            lv_roller_set_options(mHourRoller, mHourOptionsBuf, LV_ROLLER_MODE_NORMAL);
            lv_roller_set_visible_row_count(mHourRoller, 1);
            uint32_t selIdx = 0U;
            for (uint8_t i = 0U; i < mAvailableHourCount; ++i)
            {
                if (mAvailableHours[i] == initialHour)
                {
                    selIdx = i;
                    break;
                }
            }
            lv_roller_set_selected(mHourRoller, selIdx, LV_ANIM_OFF);
            lv_obj_set_size(mHourRoller, 68, 32);
            lv_obj_set_pos(mHourRoller, 8, 20);
            styleHourRoller(mHourRoller);
        }

        const int32_t initialCenti =
            std::clamp(static_cast<int32_t>(std::floor((initialRate * 100.0f) + 0.5f)), 0, mMaxRateCentiUph);
        mRateSpinbox = lv_spinbox_create(mRoot);
        lv_spinbox_set_range(mRateSpinbox, 0, mMaxRateCentiUph);
        lv_spinbox_set_rollover(mRateSpinbox, false);
        lv_spinbox_set_digit_format(mRateSpinbox, 4, 2);
        lv_spinbox_set_cursor_pos(mRateSpinbox, 2);
        lv_spinbox_set_value(mRateSpinbox, initialCenti);
        lv_obj_set_size(mRateSpinbox, 86, 32);
        lv_obj_set_pos(mRateSpinbox, 82, 20);
        styleBasalSpinbox(mRateSpinbox);
        lv_obj_add_event_cb(
            mRateSpinbox,
            [](lv_event_t *e) {
                auto *self = static_cast<BasalEditorScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->updateEditFooter();
                }
            },
            LV_EVENT_VALUE_CHANGED, this);

        lv_obj_t *unitLbl = lv_label_create(mRoot);
        lv_label_set_text(unitLbl, "U/h");
        lv_obj_set_style_text_font(unitLbl, fontXs(), LV_PART_MAIN);
        lv_obj_set_style_text_color(unitLbl, colorViolet(), LV_PART_MAIN);
        lv_obj_set_pos(unitLbl, 171, 29);

        mFooterLabel = lv_label_create(mRoot);
        lv_obj_set_style_text_font(mFooterLabel, fontXs(), LV_PART_MAIN);
        lv_obj_set_pos(mFooterLabel, 8, 57);
        updateEditFooter();

        const int32_t btnH = canDelete ? 22 : 28;
        mPrimaryBtn = lv_button_create(mRoot);
        styleActionButton(mPrimaryBtn, false);
        lv_obj_set_size(mPrimaryBtn, 68, btnH);
        lv_obj_set_pos(mPrimaryBtn, 208, canDelete ? 3 : 6);
        lv_label_set_text(lv_label_create(mPrimaryBtn), "Done");
        lv_obj_center(lv_obj_get_child(mPrimaryBtn, 0));
        lv_obj_add_event_cb(
            mPrimaryBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<BasalEditorScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->commitEditedSegment();
                }
            },
            LV_EVENT_CLICKED, this);

        if (canDelete)
        {
            mDeleteBtn = lv_button_create(mRoot);
            styleActionButton(mDeleteBtn, true);
            lv_obj_set_size(mDeleteBtn, 68, btnH);
            lv_obj_set_pos(mDeleteBtn, 208, 27);
            lv_label_set_text(lv_label_create(mDeleteBtn), "Delete");
            lv_obj_center(lv_obj_get_child(mDeleteBtn, 0));
            lv_obj_add_event_cb(
                mDeleteBtn,
                [](lv_event_t *e) {
                    auto *self = static_cast<BasalEditorScreen *>(lv_event_get_user_data(e));
                    if (self != nullptr)
                    {
                        if (self->mDraft.deleteSegment(self->mEditingIndex))
                        {
                            self->mFocusedListIndex =
                                (self->mEditingIndex > 0U) ? static_cast<uint8_t>(self->mEditingIndex - 1U) : 0U;
                            self->mPageIndex = static_cast<uint8_t>(self->mFocusedListIndex / SEGMENTS_PER_PAGE);
                        }
                        self->mViewMode = ViewMode::LIST;
                        self->rebuildView();
                    }
                },
                LV_EVENT_CLICKED, this);
        }

        mSecondaryBtn = lv_button_create(mRoot);
        styleActionButton(mSecondaryBtn, false);
        lv_obj_set_size(mSecondaryBtn, 68, btnH);
        lv_obj_set_pos(mSecondaryBtn, 208, canDelete ? 51 : 42);
        lv_label_set_text(lv_label_create(mSecondaryBtn), "Cancel");
        lv_obj_center(lv_obj_get_child(mSecondaryBtn, 0));
        lv_obj_add_event_cb(
            mSecondaryBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<BasalEditorScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->mViewMode = ViewMode::LIST;
                    self->rebuildView();
                }
            },
            LV_EVENT_CLICKED, this);

        if (mHourRoller != nullptr)
        {
            lv_group_focus_obj(mHourRoller);
            lv_group_set_editing(lv_group_get_default(), false);
        }
        else
        {
            lv_group_focus_obj(mRateSpinbox);
            lv_group_set_editing(lv_group_get_default(), true);
        }
    }

    void BasalEditorScreen::commitEditedSegment()
    {
        if (mRateSpinbox == nullptr)
        {
            return;
        }
        const float rate = static_cast<float>(lv_spinbox_get_value(mRateSpinbox)) / 100.0f;
        uint8_t hour = 0U;
        if (mHourRoller != nullptr && mAvailableHourCount > 0U)
        {
            const uint32_t idx = lv_roller_get_selected(mHourRoller);
            hour = (idx < mAvailableHourCount) ? mAvailableHours[idx] : mAvailableHours[0];
        }

        uint8_t newIdx = 0U;
        if (mAddingSegment)
        {
            if (mDraft.addSegment(hour, rate, &newIdx))
            {
                mFocusedListIndex = newIdx;
                mPageIndex = static_cast<uint8_t>(newIdx / SEGMENTS_PER_PAGE);
            }
        }
        else
        {
            if (mDraft.updateSegment(mEditingIndex, hour, rate, &newIdx))
            {
                mFocusedListIndex = newIdx;
                mPageIndex = static_cast<uint8_t>(newIdx / SEGMENTS_PER_PAGE);
            }
        }
        mViewMode = ViewMode::LIST;
        rebuildView();
    }

    void BasalEditorScreen::updateEditFooter()
    {
        if (mFooterLabel == nullptr || mRateSpinbox == nullptr)
        {
            return;
        }
        const float rate = static_cast<float>(lv_spinbox_get_value(mRateSpinbox)) / 100.0f;
        const float maxR = maxRateUph();
        char buf[32];
        if (rate >= (maxR * 0.8f))
        {
            snprintf(buf, sizeof(buf), "Max basal: %.2f U/h", static_cast<double>(maxR));
            lv_obj_set_style_text_color(mFooterLabel, colorAmber(), LV_PART_MAIN);
        }
        else
        {
            snprintf(buf, sizeof(buf), "TDB: %.1f U", static_cast<double>(mDraft.totalDailyBasalUnits()));
            lv_obj_set_style_text_color(mFooterLabel, colorTextMuted(), LV_PART_MAIN);
        }
        lv_label_set_text(mFooterLabel, buf);
    }

    void BasalEditorScreen::buildConfirmSaveView()
    {
        const bool valid = mDraft.isValid(maxRateUph());

        lv_obj_t *title = lv_label_create(mRoot);
        lv_label_set_text(title, "Save Basal Schedule?");
        lv_obj_set_style_text_font(title, fontSm(), LV_PART_MAIN);
        lv_obj_set_style_text_color(title, colorViolet(), LV_PART_MAIN);
        lv_obj_set_pos(title, 8, 6);

        char tdbBuf[32];
        snprintf(tdbBuf, sizeof(tdbBuf), "TDB: %.2f U/day", static_cast<double>(mDraft.totalDailyBasalUnits()));
        lv_obj_t *tdbLbl = lv_label_create(mRoot);
        lv_label_set_text(tdbLbl, tdbBuf);
        lv_obj_set_style_text_font(tdbLbl, fontMd(), LV_PART_MAIN);
        lv_obj_set_style_text_color(tdbLbl, colorTextPrimary(), LV_PART_MAIN);
        lv_obj_set_pos(tdbLbl, 8, 28);

        char detailBuf[32];
        if (valid)
        {
            snprintf(detailBuf, sizeof(detailBuf), "%u segment%s (1h steps)",
                     static_cast<unsigned>(mDraft.segmentCount()), (mDraft.segmentCount() == 1U) ? "" : "s");
        }
        else
        {
            snprintf(detailBuf, sizeof(detailBuf), "Exceeds max %.2f U/h", static_cast<double>(maxRateUph()));
        }
        lv_obj_t *detail = lv_label_create(mRoot);
        lv_label_set_text(detail, detailBuf);
        lv_obj_set_style_text_font(detail, fontXs(), LV_PART_MAIN);
        lv_obj_set_style_text_color(detail, valid ? colorTextMuted() : colorRed(), LV_PART_MAIN);
        lv_obj_set_pos(detail, 8, 54);

        mPrimaryBtn = lv_button_create(mRoot);
        styleActionButton(mPrimaryBtn, false);
        lv_obj_set_size(mPrimaryBtn, 72, 28);
        lv_obj_set_pos(mPrimaryBtn, 204, 6);
        lv_label_set_text(lv_label_create(mPrimaryBtn), "Save");
        lv_obj_center(lv_obj_get_child(mPrimaryBtn, 0));
        lv_obj_add_event_cb(
            mPrimaryBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<BasalEditorScreen *>(lv_event_get_user_data(e));
                if (self != nullptr && self->mDraft.isValid(self->maxRateUph()) && self->mCallbacks.onSave != nullptr)
                {
                    self->mCallbacks.onSave(self->mCallbacks.userData, self->mDraft.profile());
                }
            },
            LV_EVENT_CLICKED, this);

        mSecondaryBtn = lv_button_create(mRoot);
        styleActionButton(mSecondaryBtn, false);
        lv_obj_set_size(mSecondaryBtn, 72, 28);
        lv_obj_set_pos(mSecondaryBtn, 204, 42);
        lv_label_set_text(lv_label_create(mSecondaryBtn), "Back");
        lv_obj_center(lv_obj_get_child(mSecondaryBtn, 0));
        lv_obj_add_event_cb(
            mSecondaryBtn,
            [](lv_event_t *e) {
                auto *self = static_cast<BasalEditorScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->mViewMode = ViewMode::LIST;
                    self->rebuildView();
                }
            },
            LV_EVENT_CLICKED, this);

        lv_group_focus_obj(valid ? mPrimaryBtn : mSecondaryBtn);
        lv_group_set_editing(lv_group_get_default(), false);
    }
} // namespace hmi_ui
