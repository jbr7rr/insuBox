#ifndef HMI_UI_BASAL_EDITOR_SCREEN_H
#define HMI_UI_BASAL_EDITOR_SCREEN_H

#include <array>
#include <cstdint>
#include <hmi/BasalScheduleDraft.h>
#include <hmi/HmiState.h>
#include <lvgl.h>

namespace hmi_ui
{
    /**
     * @brief Callbacks invoked by `BasalEditorScreen` user actions.
     */
    struct BasalEditorCallbacks
    {
        void *userData{nullptr};
        void (*onSave)(void *userData, const BasalProfile &profile, uint8_t templateNumber,
                       uint32_t expectedRevision){nullptr};
        void (*onClose)(void *userData){nullptr};
    };

    /**
     * @brief 24-hour Basal Schedule editor screen (`284 x 76 px`, 1-hour increments).
     *
     * @details Maintains a local `BasalScheduleDraft` isolated from the live profile until
     * click-to-confirm Save (showing computed Total Daily Basal). Uses bounded pagination
     * (`SEGMENTS_PER_PAGE` rows) so LVGL heap usage stays O(1) even with all 24 segments.
     */
    class BasalEditorScreen
    {
    public:
        enum class ViewMode : uint8_t
        {
            LIST = 0U,
            EDIT_SEGMENT,
            CONFIRM_SAVE
        };

        static constexpr float DEFAULT_MAX_BASAL_RATE_UPH = 5.0f;
        static constexpr uint8_t SEGMENTS_PER_PAGE = 3U;

        /**
         * @brief Build the basal schedule editor inside @p parent.
         *
         * @param parent Active LVGL screen object.
         * @param state Current HMI state supplying safety limits.
         * @param profile Loaded basal profile to edit.
         * @param templateNumber 1-based template number being edited.
         * @param expectedRevision Revision captured when the template was loaded.
         * @param callbacks User action callbacks.
         */
        void create(lv_obj_t *parent, const HmiState &state, const BasalProfile &profile, uint8_t templateNumber,
                    uint32_t expectedRevision, const BasalEditorCallbacks &callbacks);

        /**
         * @brief Clear internal widget pointers before the parent screen is cleaned.
         */
        void reset();

        /**
         * @brief Return whether the screen widgets are currently instantiated.
         *
         * @return True if created, false otherwise.
         */
        bool isCreated() const
        {
            return mRoot != nullptr;
        }

        /**
         * @brief Return the current editor sub-view.
         *
         * @return Current `ViewMode`.
         */
        ViewMode viewMode() const
        {
            return mViewMode;
        }

        /**
         * @brief Return read-only access to the working `BasalScheduleDraft`.
         *
         * @return Const reference to the draft model.
         */
        const BasalScheduleDraft &draft() const
        {
            return mDraft;
        }

        /**
         * @brief Return the active maximum basal rate ceiling in U/h.
         *
         * @return Maximum selectable basal rate in U/h.
         */
        float maxRateUph() const
        {
            return static_cast<float>(mMaxRateCentiUph) / 100.0f;
        }

        /**
         * @brief Return the current 0-based page index in LIST mode.
         *
         * @return Current page index.
         */
        uint8_t currentPage() const
        {
            return mPageIndex;
        }

        /**
         * @brief Return the total number of pages in LIST mode.
         *
         * @return Page count (>= 1).
         */
        uint8_t pageCount() const;

        /**
         * @brief Open the Add Segment view programmatically (for tests).
         */
        void openAddSegment();

        /**
         * @brief Open the Edit Segment view for @p index programmatically (for tests).
         *
         * @param index Segment index (`0..draft().segmentCount()-1`).
         */
        void openEditSegment(uint8_t index);

        /**
         * @brief Open the Save Confirmation view programmatically (for tests).
         */
        void openConfirmSave();

        /**
         * @brief Return the root container object (for tests).
         *
         * @return Root object pointer or nullptr.
         */
        lv_obj_t *root() const
        {
            return mRoot;
        }

        /**
         * @brief Return the hour roller widget in EDIT_SEGMENT mode (nullptr for segment 0).
         *
         * @return Hour roller pointer or nullptr.
         */
        lv_obj_t *hourRoller() const
        {
            return mHourRoller;
        }

        /**
         * @brief Return the rate spinbox widget in EDIT_SEGMENT mode.
         *
         * @return Rate spinbox pointer or nullptr.
         */
        lv_obj_t *rateSpinbox() const
        {
            return mRateSpinbox;
        }

        /**
         * @brief Return the primary button on the current view (for tests).
         *
         * @return Primary button pointer or nullptr.
         */
        lv_obj_t *primaryButton() const
        {
            return mPrimaryBtn;
        }

        /**
         * @brief Return the delete button in EDIT_SEGMENT mode (for tests).
         *
         * @return Delete button pointer or nullptr.
         */
        lv_obj_t *deleteButton() const
        {
            return mDeleteBtn;
        }

        /**
         * @brief Return the secondary/cancel button on the current view (for tests).
         *
         * @return Secondary button pointer or nullptr.
         */
        lv_obj_t *secondaryButton() const
        {
            return mSecondaryBtn;
        }

        /**
         * @brief Return the Add Segment button in LIST mode (for tests).
         *
         * @return Add button pointer or nullptr.
         */
        lv_obj_t *addButton() const
        {
            return mAddBtn;
        }

        /**
         * @brief Return the Save Schedule button in LIST mode (for tests).
         *
         * @return Save button pointer or nullptr.
         */
        lv_obj_t *saveButton() const
        {
            return mSaveBtn;
        }

        /**
         * @brief Return the Next Page button in LIST mode when paged (for tests).
         *
         * @return Next page button pointer or nullptr.
         */
        lv_obj_t *nextPageButton() const
        {
            return mNextPageBtn;
        }

        /**
         * @brief Return the Previous Page button in LIST mode when paged (for tests).
         *
         * @return Prev page button pointer or nullptr.
         */
        lv_obj_t *prevPageButton() const
        {
            return mPrevPageBtn;
        }

    private:
        lv_obj_t *mParent{nullptr};
        lv_obj_t *mRoot{nullptr};
        lv_obj_t *mHourRoller{nullptr};
        lv_obj_t *mRateSpinbox{nullptr};
        lv_obj_t *mFooterLabel{nullptr};
        lv_obj_t *mPrimaryBtn{nullptr};
        lv_obj_t *mDeleteBtn{nullptr};
        lv_obj_t *mSecondaryBtn{nullptr};
        lv_obj_t *mAddBtn{nullptr};
        lv_obj_t *mSaveBtn{nullptr};
        lv_obj_t *mPrevPageBtn{nullptr};
        lv_obj_t *mNextPageBtn{nullptr};

        BasalScheduleDraft mDraft{};
        BasalProfile mLiveProfile{};
        uint8_t mTemplateNumber{0U};
        bool mIsActiveTemplate{false};
        uint32_t mExpectedRevision{0U};
        BasalEditorCallbacks mCallbacks{};
        ViewMode mViewMode{ViewMode::LIST};
        int32_t mMaxRateCentiUph{500};

        bool mAddingSegment{false};
        uint8_t mEditingIndex{0U};
        uint8_t mFocusedListIndex{0U};
        uint8_t mPageIndex{0U};
        std::array<uint8_t, BasalScheduleDraft::HOURS_PER_DAY> mAvailableHours{};
        uint8_t mAvailableHourCount{0U};
        char mHourOptionsBuf[160]{};

        void rebuildView();
        void buildListView();
        void buildListHeader();
        void buildEditSegmentView();
        void buildConfirmSaveView();
        void populateAvailableHours(uint8_t currentHour);
        void commitEditedSegment();
        void updateEditFooter();
    };
} // namespace hmi_ui

#endif // HMI_UI_BASAL_EDITOR_SCREEN_H
