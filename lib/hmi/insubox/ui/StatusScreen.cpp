#include "StatusScreen.h"
#include "SafetyLimitsScreen.h"
#include "SettingsWidgets.h"
#include "UiTheme.h"

#include <cstdio>
#include <hmi/BasalScheduleDraft.h>

#if __has_include(<app_version.h>)
#include <app_version.h>
#endif

namespace hmi_ui
{
    const char *StatusScreen::firmwareVersionString()
    {
#ifdef APP_VERSION_STRING
        return "v" APP_VERSION_STRING;
#else
        return "v0.1.0-dev";
#endif
    }

    void StatusScreen::create(lv_obj_t *parent, const HmiState &state, const StatusScreenCallbacks &callbacks)
    {
        if (parent == nullptr)
        {
            return;
        }
        mCallbacks = callbacks;

        mRoot = createPageRoot(parent);

        lv_obj_t *counterLbl = nullptr;
        createSettingsHeader(
            mRoot, this, "Status",
            [](lv_event_t *e) {
                auto *self = static_cast<StatusScreen *>(lv_event_get_user_data(e));
                if (self != nullptr && self->mCallbacks.onClose != nullptr)
                {
                    self->mCallbacks.onClose(self->mCallbacks.userData);
                }
            },
            nullptr, &counterLbl);

        lv_obj_t *list = createScrollList(mRoot, counterLbl);

        lv_obj_t *firstRow = addInfoRow(list, "Last Hour", &mHourlyValue);
        addInfoRow(list, "Daily Basal", &mTdbValue);
        addInfoRow(list, "Reservoir", &mReservoirValue);
        addInfoRow(list, "Battery", &mBatteryValue);
        addInfoRow(list, "Profile", &mProfileValue);
        addInfoRow(list, "Firmware", &mFwValue);

        if (lv_group_get_default() != nullptr)
        {
            lv_group_set_editing(lv_group_get_default(), false);
        }
        if (firstRow != nullptr)
        {
            lv_group_focus_obj(firstRow);
            updateListCounterForRow(firstRow);
        }

        update(state);
    }

    lv_obj_t *StatusScreen::addInfoRow(lv_obj_t *list, const char *labelText, lv_obj_t **outValueLabel)
    {
        return addSettingsRow(
            list, this, labelText, "--",
            [](lv_event_t *e) {
                auto *self = static_cast<StatusScreen *>(lv_event_get_user_data(e));
                if (self != nullptr && self->mCallbacks.onClose != nullptr)
                {
                    self->mCallbacks.onClose(self->mCallbacks.userData);
                }
            },
            outValueLabel, true);
    }

    void StatusScreen::update(const HmiState &state)
    {
        if (mRoot == nullptr)
        {
            return;
        }
        char buf[32];

        if (mHourlyValue != nullptr)
        {
            if (state.hasPumpState)
            {
                snprintf(buf, sizeof(buf), "%.2f / %.1f U", static_cast<double>(state.pump.deliveredLastHourUnits),
                         static_cast<double>(state.pump.safetyLimits.maxHourlyDeliveryUnits));
                lv_label_set_text(mHourlyValue, buf);
            }
            else
            {
                lv_label_set_text(mHourlyValue, "--");
            }
        }

        if (mTdbValue != nullptr)
        {
            if (state.hasPumpState)
            {
                BasalScheduleDraft draft{};
                draft.loadFrom(state.pump.basalProfile);
                snprintf(buf, sizeof(buf), "%.2f U/d", static_cast<double>(draft.totalDailyBasalUnits()));
                lv_label_set_text(mTdbValue, buf);
            }
            else
            {
                lv_label_set_text(mTdbValue, "--");
            }
        }

        if (mReservoirValue != nullptr)
        {
            if (!state.hasPumpState)
            {
                lv_label_set_text(mReservoirValue, "--");
            }
            else if (!state.pump.reservoirAttached)
            {
                lv_label_set_text(mReservoirValue, "Detached");
            }
            else if (!state.pump.reservoirLevelKnown)
            {
                lv_label_set_text(mReservoirValue, "Unknown");
            }
            else
            {
                snprintf(buf, sizeof(buf), "%.1f U", static_cast<double>(state.pump.reservoirLevelUnits));
                lv_label_set_text(mReservoirValue, buf);
            }
        }

        if (mBatteryValue != nullptr)
        {
            if (state.hasBatteryState)
            {
                snprintf(buf, sizeof(buf), "%u%% (%u mV)", static_cast<unsigned>(state.battery.socPercent),
                         static_cast<unsigned>(state.battery.voltageMv));
                lv_label_set_text(mBatteryValue, buf);
            }
            else
            {
                lv_label_set_text(mBatteryValue, "--");
            }
        }

        if (mProfileValue != nullptr)
        {
            lv_label_set_text(
                mProfileValue,
                state.hasPumpState ? SafetyLimitsScreen::patientTypeLabel(state.pump.safetyLimits.patientType) : "--");
        }

        if (mFwValue != nullptr)
        {
            lv_label_set_text(mFwValue, firmwareVersionString());
        }
    }

    void StatusScreen::reset()
    {
        mRoot = nullptr;
        mHourlyValue = nullptr;
        mTdbValue = nullptr;
        mReservoirValue = nullptr;
        mBatteryValue = nullptr;
        mProfileValue = nullptr;
        mFwValue = nullptr;
    }
} // namespace hmi_ui
