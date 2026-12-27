#ifndef HMI_UI_SAFETY_LIMITS_SCREEN_H
#define HMI_UI_SAFETY_LIMITS_SCREEN_H

#include <cstdint>
#include <hmi/HmiState.h>
#include <lvgl.h>
#include <pump/SafetyTypes.h>

namespace hmi_ui
{
    /**
     * @brief Callbacks invoked by `SafetyLimitsScreen` user actions.
     */
    struct SafetyLimitsScreenCallbacks
    {
        void *userData{nullptr};
        void (*onSaveLimits)(void *userData, const SafetyLimits &limits){nullptr};
        void (*onRequestHoldConfirm)(void *userData, const SafetyLimits &limits){nullptr};
        void (*onClose)(void *userData){nullptr};
    };

    /**
     * @brief Patient-type and therapy safety limits editor screen (`284 x 76 px`).
     *
     * @details Allows selecting `PatientType` (`Child`, `Adult`, `Insulin Resistant`) and editing
     * `Max Bolus`, `Max Basal`, `Max Hourly`, and `Low Reservoir` within the selected tier's hard ceilings.
     * Raising the tier or any insulin limit triggers 1.5 s hold-to-confirm via `onRequestHoldConfirm`;
     * lowering or unchanged-risk edits use click-to-confirm via `onSaveLimits`.
     */
    class SafetyLimitsScreen
    {
    public:
        enum class ViewMode : uint8_t
        {
            OVERVIEW = 0U,
            EDIT_PATIENT_TYPE,
            EDIT_LIMIT,
            CONFIRM_SAVE
        };

        enum class LimitField : uint8_t
        {
            MAX_BOLUS = 0U,
            MAX_BASAL,
            MAX_HOURLY,
            LOW_RESERVOIR
        };

        /**
         * @brief Build the safety limits editor inside @p parent.
         *
         * @param parent Active LVGL screen object.
         * @param state Current HMI state supplying active `SafetyLimits`.
         * @param callbacks User action callbacks.
         */
        void create(lv_obj_t *parent, const HmiState &state, const SafetyLimitsScreenCallbacks &callbacks);

        /**
         * @brief Refresh baseline limits if pump state arrives or changes externally, invalidating stale drafts.
         *
         * @param state Updated HMI state snapshot.
         * @param preserveModalFocus True when a modal overlay owns input focus above this screen.
         */
        void onStateUpdated(const HmiState &state, bool preserveModalFocus = false);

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
         * @brief Return the current sub-view mode.
         *
         * @return Current `ViewMode`.
         */
        ViewMode viewMode() const
        {
            return mViewMode;
        }

        /**
         * @brief Return the currently edited draft `SafetyLimits`.
         *
         * @return Const reference to the draft limits.
         */
        const SafetyLimits &draft() const
        {
            return mDraft;
        }

        /**
         * @brief Return whether the draft differs from the original active limits.
         *
         * @return True if modified, false otherwise.
         */
        bool isDirty() const;

        /**
         * @brief Return whether a valid therapy snapshot baseline has been loaded.
         *
         * @return True if editing is enabled against live pump limits, false otherwise.
         */
        bool hasBaseline() const
        {
            return mHasBaseline;
        }

        /**
         * @brief Compare two `SafetyLimits` structs for equality of user-editable safety fields.
         *
         * @param a First limits struct.
         * @param b Second limits struct.
         * @return True if patient type and all editable thresholds match, false otherwise.
         */
        static bool limitsEqual(const SafetyLimits &a, const SafetyLimits &b);

        /**
         * @brief Format a short display name for a `PatientType`.
         *
         * @param type Patient type enum value.
         * @return Static display string (`"Child"`, `"Adult"`, or `"Insulin Res."`).
         */
        static const char *patientTypeLabel(PatientType type);

        /**
         * @brief Return the root container widget (for tests).
         *
         * @return Root object pointer or nullptr.
         */
        lv_obj_t *root() const
        {
            return mRoot;
        }

        /**
         * @brief Return the active numeric spinbox when in `EDIT_LIMIT` mode (for tests).
         *
         * @return Spinbox pointer or nullptr.
         */
        lv_obj_t *spinbox() const
        {
            return mSpinbox;
        }

        /**
         * @brief Return the primary action button on the current view (for tests).
         *
         * @return Primary button pointer or nullptr.
         */
        lv_obj_t *primaryButton() const
        {
            return mPrimaryBtn;
        }

    private:
        lv_obj_t *mParent{nullptr};
        lv_obj_t *mRoot{nullptr};
        lv_obj_t *mSpinbox{nullptr};
        lv_obj_t *mPrimaryBtn{nullptr};

        SafetyLimits mOriginal{};
        SafetyLimits mDraft{};
        SafetyLimitsScreenCallbacks mCallbacks{};
        ViewMode mViewMode{ViewMode::OVERVIEW};
        LimitField mEditingField{LimitField::MAX_BOLUS};
        bool mHasBaseline{false};
        bool mPreserveModalFocus{false};

        void rebuildView();
        void buildUnavailableView();
        void buildOverview();
        void buildPatientTypeView();
        void buildEditLimitView();
        void buildConfirmSaveView();
        void applyPatientType(PatientType newType);
        void commitSpinboxValue();
        lv_obj_t *createHeader(const char *title, lv_event_cb_t backCb);
        lv_obj_t *addRow(lv_obj_t *list, const char *leftText, const char *rightText, lv_event_cb_t clickCb);
    };
} // namespace hmi_ui

#endif // HMI_UI_SAFETY_LIMITS_SCREEN_H
