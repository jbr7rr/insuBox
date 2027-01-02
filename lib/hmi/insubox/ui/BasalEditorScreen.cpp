#include "BasalEditorScreen.h"
#include "SettingsWidgets.h"
#include "UiTheme.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace hmi_ui
{
    namespace
    {
        lv_obj_t *createListRow(lv_obj_t *list, const char *leftText, const char *rightText)
        {
            return addSettingsRow(list, nullptr, leftText, rightText, nullptr);
        }
    } // namespace

    uint8_t BasalEditorScreen::pageCount() const
    {
        const uint8_t count = mDraft.segmentCount();
        if (count == 0U)
        {
            return 1U;
        }
        return static_cast<uint8_t>((count + SEGMENTS_PER_PAGE - 1U) / SEGMENTS_PER_PAGE);
    }

    void BasalEditorScreen::create(lv_obj_t *parent, const HmiState &state, const BasalProfile &profile,
                                   uint8_t templateNumber, uint32_t expectedRevision,
                                   const BasalEditorCallbacks &callbacks)
    {
        reset();
        if (parent == nullptr)
        {
            return;
        }

        mParent = parent;
        mCallbacks = callbacks;
        mMaxRateCentiUph = resolveMaxBasalRateCentiUph(state);
        mLiveProfile = profile;
        mTemplateNumber = templateNumber;
        mIsActiveTemplate = state.hasPumpState && BasalProfileTemplates::isValidTemplateNumber(templateNumber) &&
                            state.pump.activeBasalTemplate == templateNumber;
        mExpectedRevision = expectedRevision;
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
        const uint8_t pages = pageCount();
        char titleBuf[28];
        if (BasalProfileTemplates::isValidTemplateNumber(mTemplateNumber))
        {
            if (pages > 1U)
            {
                snprintf(titleBuf, sizeof(titleBuf), mIsActiveTemplate ? "P%u* (%u/%u)" : "P%u (%u/%u)",
                         static_cast<unsigned>(mTemplateNumber), static_cast<unsigned>(mPageIndex + 1U),
                         static_cast<unsigned>(pages));
            }
            else
            {
                snprintf(titleBuf, sizeof(titleBuf), mIsActiveTemplate ? "Profile %u (Active)" : "Profile %u",
                         static_cast<unsigned>(mTemplateNumber));
            }
        }
        else if (pages > 1U)
        {
            snprintf(titleBuf, sizeof(titleBuf), "Basal (%u/%u)", static_cast<unsigned>(mPageIndex + 1U),
                     static_cast<unsigned>(pages));
        }
        else
        {
            snprintf(titleBuf, sizeof(titleBuf), "Basal Schedule");
        }

        lv_obj_t *rightLbl = nullptr;
        createSettingsHeader(
            mRoot, this, titleBuf,
            [](lv_event_t *e) {
                auto *self = static_cast<BasalEditorScreen *>(lv_event_get_user_data(e));
                if (self != nullptr && self->mCallbacks.onClose != nullptr)
                {
                    self->mCallbacks.onClose(self->mCallbacks.userData);
                }
            },
            nullptr, &rightLbl);

        if (rightLbl != nullptr)
        {
            char tdbBuf[20];
            snprintf(tdbBuf, sizeof(tdbBuf), "Daily: %.1f U", static_cast<double>(mDraft.totalDailyBasalUnits()));
            lv_label_set_text(rightLbl, tdbBuf);
        }
    }

    void BasalEditorScreen::buildListView()
    {
        const uint8_t pages = pageCount();
        if (mPageIndex >= pages)
        {
            mPageIndex = static_cast<uint8_t>(pages - 1U);
        }

        lv_obj_set_flex_flow(mRoot, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_all(mRoot, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_gap(mRoot, 0, LV_PART_MAIN);

        buildListHeader();

        lv_obj_t *list = createScrollList(mRoot);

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
        lv_label_set_text(title, mAddingSegment ? "ADD SEGMENT" : "EDIT SEGMENT");
        lv_obj_set_style_text_font(title, fontXs(), LV_PART_MAIN);
        lv_obj_set_style_text_color(title, colorViolet(), LV_PART_MAIN);
        lv_obj_set_pos(title, 8, 4);

        if (lockedStart)
        {
            lv_obj_t *fixedBox = lv_obj_create(mRoot);
            lv_obj_remove_style_all(fixedBox);
            lv_obj_set_size(fixedBox, 62, 34);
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
            lv_obj_set_size(mHourRoller, 62, 34);
            lv_obj_set_pos(mHourRoller, 8, 20);
            styleStandardRoller(mHourRoller);
        }

        const int32_t initialCenti =
            std::clamp(static_cast<int32_t>(std::floor((initialRate * 100.0f) + 0.5f)), 0, mMaxRateCentiUph);
        mRateSpinbox = lv_spinbox_create(mRoot);
        lv_spinbox_set_range(mRateSpinbox, 0, mMaxRateCentiUph);
        lv_spinbox_set_rollover(mRateSpinbox, false);
        lv_spinbox_set_digit_format(mRateSpinbox, 4, 2);
        lv_spinbox_set_cursor_pos(mRateSpinbox, 2);
        lv_spinbox_set_value(mRateSpinbox, initialCenti);
        lv_obj_set_size(mRateSpinbox, 100, 34);
        lv_obj_set_pos(mRateSpinbox, 74, 20);
        styleStandardSpinbox(mRateSpinbox, fontXl());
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
        lv_obj_set_pos(unitLbl, 177, 30);

        mFooterLabel = lv_label_create(mRoot);
        lv_obj_set_style_text_font(mFooterLabel, fontXs(), LV_PART_MAIN);
        lv_obj_set_pos(mFooterLabel, 8, 57);
        updateEditFooter();

        const int32_t btnH = canDelete ? ACTION_BTN_COMPACT_HEIGHT : ACTION_BTN_HEIGHT;
        mPrimaryBtn = createActionBtn(
            mRoot, "Done", false, ACTION_COL_X, canDelete ? 3 : ACTION_TOP_Y, ACTION_BTN_WIDTH, btnH,
            [](lv_event_t *e) {
                auto *self = static_cast<BasalEditorScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->commitEditedSegment();
                }
            },
            this);

        if (canDelete)
        {
            mDeleteBtn = createActionBtn(
                mRoot, "Delete", true, ACTION_COL_X, 27, ACTION_BTN_WIDTH, btnH,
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
                this);
        }

        mSecondaryBtn = createActionBtn(
            mRoot, "Cancel", false, ACTION_COL_X, canDelete ? 51 : ACTION_BOT_Y, ACTION_BTN_WIDTH, btnH,
            [](lv_event_t *e) {
                auto *self = static_cast<BasalEditorScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->mViewMode = ViewMode::LIST;
                    self->rebuildView();
                }
            },
            this);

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
            snprintf(buf, sizeof(buf), "Daily: %.1f U", static_cast<double>(mDraft.totalDailyBasalUnits()));
            lv_obj_set_style_text_color(mFooterLabel, colorTextMuted(), LV_PART_MAIN);
        }
        lv_label_set_text(mFooterLabel, buf);
    }

    void BasalEditorScreen::buildConfirmSaveView()
    {
        const bool valid = mDraft.isValid(maxRateUph());

        lv_obj_t *title = lv_label_create(mRoot);
        if (BasalProfileTemplates::isValidTemplateNumber(mTemplateNumber))
        {
            char saveTitle[28];
            snprintf(saveTitle, sizeof(saveTitle), "Save Profile %u?", static_cast<unsigned>(mTemplateNumber));
            lv_label_set_text(title, saveTitle);
        }
        else
        {
            lv_label_set_text(title, "Save Basal Schedule?");
        }
        lv_obj_set_style_text_font(title, fontSm(), LV_PART_MAIN);
        lv_obj_set_style_text_color(title, colorViolet(), LV_PART_MAIN);
        lv_obj_set_pos(title, 8, 6);

        char tdbBuf[32];
        snprintf(tdbBuf, sizeof(tdbBuf), "Daily: %.2f U/d", static_cast<double>(mDraft.totalDailyBasalUnits()));
        lv_obj_t *tdbLbl = lv_label_create(mRoot);
        lv_label_set_text(tdbLbl, tdbBuf);
        lv_obj_set_style_text_font(tdbLbl, fontSm(), LV_PART_MAIN);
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

        mPrimaryBtn = createActionBtn(
            mRoot, "Save", false, ACTION_COL_X, ACTION_TOP_Y, ACTION_BTN_WIDTH, ACTION_BTN_HEIGHT,
            [](lv_event_t *e) {
                auto *self = static_cast<BasalEditorScreen *>(lv_event_get_user_data(e));
                if (self != nullptr && self->mDraft.isValid(self->maxRateUph()) && self->mCallbacks.onSave != nullptr)
                {
                    self->mCallbacks.onSave(self->mCallbacks.userData, self->mDraft.profile(), self->mTemplateNumber,
                                            self->mExpectedRevision);
                }
            },
            this);

        mSecondaryBtn = createActionBtn(
            mRoot, "Back", false, ACTION_COL_X, ACTION_BOT_Y, ACTION_BTN_WIDTH, ACTION_BTN_HEIGHT,
            [](lv_event_t *e) {
                auto *self = static_cast<BasalEditorScreen *>(lv_event_get_user_data(e));
                if (self != nullptr)
                {
                    self->mViewMode = ViewMode::LIST;
                    self->rebuildView();
                }
            },
            this);

        lv_group_focus_obj(valid ? mPrimaryBtn : mSecondaryBtn);
        lv_group_set_editing(lv_group_get_default(), false);
    }
} // namespace hmi_ui
