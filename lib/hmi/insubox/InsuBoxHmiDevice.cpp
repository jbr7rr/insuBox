#include <algorithm>
#include <cstdio>
#include <hmi/insubox/InsuBoxHmiDevice.h>

#include <ctime>
#include <lvgl.h>
#include <lvgl_input_device.h>
#include <lvgl_zephyr.h>
#include <utils/IClock.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/display.h>
#include <zephyr/drivers/pwm.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/pm/device.h>

#include "ui/AlarmOverlay.h"
#include "ui/BasalEditorScreen.h"
#include "ui/BolusScreen.h"
#include "ui/HoldConfirmScreen.h"
#include "ui/KeylockOverlay.h"
#include "ui/KeylockState.h"
#include "ui/MainScreen.h"
#include "ui/PairPhoneScreen.h"
#include "ui/SafetyLimitsScreen.h"
#include "ui/SettingsScreen.h"
#include "ui/SettingsWidgets.h"
#include "ui/StatusScreen.h"
#include "ui/TbrScreen.h"
#include "ui/TimeScreen.h"
#include "ui/TimeText.h"
#include "ui/UiTheme.h"
#include "ui/WakeKeyFilter.h"

#define LOG_LEVEL LOG_LEVEL_DBG
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_insubox_hmi_device);

namespace
{
#if DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(pwm_backlight))
    const struct pwm_dt_spec sBacklightPwm = PWM_DT_SPEC_GET(DT_ALIAS(pwm_backlight));
#endif
    InsuBoxHmiDevice *sWakeFilterDevice = nullptr;
} // namespace

struct InsuBoxHmiDevice::UiInstances
{
    hmi_ui::WakeKeyFilter wakeFilter{};
    hmi_ui::KeylockState keylock{};
    hmi_ui::KeylockOverlay keylockOverlay{};
    hmi_ui::MainScreen mainScreen{};
    hmi_ui::BolusScreen bolusScreen{};
    hmi_ui::HoldConfirmScreen holdConfirmScreen{};
    hmi_ui::AlarmOverlay alarmOverlay{};
    hmi_ui::TbrScreen tbrScreen{};
    hmi_ui::BasalEditorScreen basalEditorScreen{};
    hmi_ui::SafetyLimitsScreen safetyLimitsScreen{};
    hmi_ui::StatusScreen statusScreen{};
    hmi_ui::SettingsScreen settingsScreen{};
    hmi_ui::PairPhoneScreen pairPhoneScreen{};
    hmi_ui::TimeScreen timeScreen{};
};

InsuBoxHmiDevice::UiInstances &InsuBoxHmiDevice::uiInstances()
{
    static UiInstances instances;
    return instances;
}

InsuBoxHmiDevice::InsuBoxHmiDevice(IHmiCallback &hmiCallback, k_work_q &workQueue)
    : mHmiCallback(hmiCallback), mWorkQueue(workQueue), mWakeFilter(uiInstances().wakeFilter),
      mKeylock(uiInstances().keylock), mKeylockOverlay(uiInstances().keylockOverlay),
      mMainScreen(uiInstances().mainScreen), mBolusScreen(uiInstances().bolusScreen),
      mHoldConfirmScreen(uiInstances().holdConfirmScreen), mAlarmOverlay(uiInstances().alarmOverlay),
      mTbrScreen(uiInstances().tbrScreen), mBasalEditorScreen(uiInstances().basalEditorScreen),
      mSafetyLimitsScreen(uiInstances().safetyLimitsScreen), mStatusScreen(uiInstances().statusScreen),
      mSettingsScreen(uiInstances().settingsScreen), mPairPhoneScreen(uiInstances().pairPhoneScreen),
      mTimeScreen(uiInstances().timeScreen)
{
    LOG_DBG("InsuBoxHmiDevice constructor");

    mDisplayUpdateTask.device = this;
    k_work_init_delayable(&mDisplayUpdateTask.work, [](struct k_work *work) {
        auto *container = CONTAINER_OF(work, DisplayUpdateTask, work);
        container->device->displayUpdateTask();
    });
}

InsuBoxHmiDevice::~InsuBoxHmiDevice()
{
    LOG_DBG("InsuBoxHmiDevice destructor");
}

void InsuBoxHmiDevice::init()
{
    LOG_DBG("InsuBoxHmiDevice init");

    mDisplayDevice = DEVICE_DT_GET(DT_CHOSEN(zephyr_display));
    if (!device_is_ready(mDisplayDevice))
    {
        LOG_ERR("Display device not ready");
        return;
    }
    display_blanking_off(mDisplayDevice);
    setBacklight(true);

    mKeypadDevice = DEVICE_DT_GET(DT_COMPAT_GET_ANY_STATUS_OKAY(zephyr_lvgl_keypad_input));
    if (!device_is_ready(mKeypadDevice))
    {
        LOG_ERR("Keypad device not ready");
        return;
    }

    lvgl_init();

    mHmiCallback.playChime(AudioTone::HMI_WELCOME);

    lv_group_t *keypad = lv_group_create();
    lv_group_set_default(keypad);
    mInputDevice = lvgl_input_get_indev(mKeypadDevice);
    // Set encoder type because we only have 3 buttons
    lv_indev_set_type(mInputDevice, LV_INDEV_TYPE_ENCODER);
    lv_indev_set_group(mInputDevice, keypad);

    // Wrap the Zephyr keypad read callback so wake presses on any key (Up, Down, Enter)
    // are consumed before LVGL encoder navigation or click dispatch.
    mOrigInputReadCb = lv_indev_get_read_cb(mInputDevice);
    sWakeFilterDevice = this;
    mWakeFilter.reset();
    mKeylock.unlock();
    mKeylockOverlay.close();
    if (mOrigInputReadCb != nullptr)
    {
        lv_indev_set_read_cb(mInputDevice, [](lv_indev_t *indev, lv_indev_data_t *data) {
            if (sWakeFilterDevice != nullptr)
            {
                sWakeFilterDevice->handleInputRead(indev, data);
            }
        });
    }

    lv_indev_add_event_cb(
        mInputDevice,
        [](lv_event_t *e) {
            auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
            if (device != nullptr && device->mDisplayOn)
            {
                device->mHmiCallback.playChime(AudioTone::HMI_KEY_CLICK);
            }
        },
        LV_EVENT_PRESSED, this);

    lv_theme_t *theme = lv_theme_default_init(lv_disp_get_default(), lv_palette_main(LV_PALETTE_PURPLE),
                                              lv_palette_main(LV_PALETTE_CYAN), true, LV_FONT_DEFAULT);
    lv_display_set_theme(lv_disp_get_default(), theme);

    showMainScreen();
    k_work_schedule_for_queue(&mWorkQueue, &mDisplayUpdateTask.work, K_NO_WAIT);
}

void InsuBoxHmiDevice::onUserBtPairingRequest(struct bt_conn *conn, uint32_t passkey)
{
    LOG_DBG("passkey=%06u", passkey);
    if (!mPairPhoneScreen.isCreated())
    {
        // Leaving the page closes the pairing window, which also drops the unpaired phone.
        LOG_WRN("Pairing request ignored: the pairing page is not open");
        return;
    }
    if (mPairingConn != nullptr && mPairingConn != conn)
    {
        LOG_WRN("Pairing request refused: another phone is waiting for an answer");
        mHmiCallback.userBtPairingResponse(conn, false);
        return;
    }

    prepareModalTakeover();
    if (!mPairPhoneScreen.showPasskey(passkey))
    {
        LOG_ERR("Invalid passkey, rejecting pairing");
        mHmiCallback.userBtPairingResponse(conn, false);
        return;
    }
    mPairingConn = conn;
    lv_disp_trig_activity(nullptr);
    if (!mAlarmOverlay.isOpen())
    {
        mHmiCallback.playChime(AudioTone::HMI_CONFIRM);
    }
}

void InsuBoxHmiDevice::answerPairingRequest(bool accept)
{
    if (mPairingConn == nullptr)
    {
        LOG_WRN("No pairing request to answer");
        return;
    }
    bt_conn *conn = mPairingConn;
    mPairingConn = nullptr;
    mHmiCallback.userBtPairingResponse(conn, accept);
}

void InsuBoxHmiDevice::dropPairingRequest(const bt_conn *conn)
{
    if (mPairingConn == nullptr || mPairingConn != conn)
    {
        return;
    }
    mPairingConn = nullptr;
    mPairPhoneScreen.hidePasskey();
}

void InsuBoxHmiDevice::onBtBluetoothStateChanged(struct bt_conn *conn, BtState state)
{
    LOG_DBG("state=%d", static_cast<int>(state));
    if (state == BtState::BT_STATE_DISCONNECTED)
    {
        dropPairingRequest(conn);
    }
}

void InsuBoxHmiDevice::onBtPairingStateChanged(const BtPairingStateChanged &pairing)
{
    LOG_DBG("pairing state=%u", static_cast<unsigned>(pairing.state));
    if (pairing.state == BtPairingState::SUCCEEDED || pairing.state == BtPairingState::FAILED)
    {
        // The phone answered or gave up: the passkey prompt no longer applies.
        dropPairingRequest(pairing.conn);
    }
    mPairPhoneScreen.update(pairing.state, pairing.remainingSec, pairing.hasBondedPhone);
}

bool InsuBoxHmiDevice::updateSettingsPages()
{
    if (mSettingsScreen.isCreated())
    {
        mSettingsScreen.updateState(mState, mAlarmOverlay.isOpen());
        return true;
    }
    if (mTimeScreen.isCreated())
    {
        mTimeScreen.updateState(mState, mAlarmOverlay.isOpen());
        return true;
    }
    return false;
}

bool InsuBoxHmiDevice::isTherapyChoiceOutdated() const
{
    const bool isConfirming = mHoldConfirmScreen.isCreated() && mPendingConfirmKind == PendingConfirmKind::THERAPY;
    return (mOnTherapyMenu && mTherapyMenuStopped != mState.pump.therapyStopped) ||
           (isConfirming && mPendingTherapyStop == mState.pump.therapyStopped);
}

void InsuBoxHmiDevice::onStateUpdated(const HmiState &state)
{
    mState = state;
    if (mState.hasBolusProgress && !mState.bolusProgress.completed && mState.bolusProgress.requestedAmount > 0.0f)
    {
        lv_disp_trig_activity(nullptr);
    }
    const bool inBolusFlow = mBolusScreen.isCreated() ||
                             (mHoldConfirmScreen.isCreated() && mPendingConfirmKind == PendingConfirmKind::BOLUS);
    if (inBolusFlow && mState.isBolusBlocked())
    {
        showMainScreen();
    }
    else if (isTherapyChoiceOutdated())
    {
        // The phone stopped or resumed the therapy: the same key press would now do something else
        mHoldConfirmScreen.cancelHold();
        showTherapyMenu();
    }
    else if (mOnMainScreen && mMainScreen.isCreated())
    {
        mMainScreen.update(mState);
    }
    else if (mOnMenuScreen && mMenuList != nullptr)
    {
        const bool hasAlerts = hasMenuAlerts();
        if (hasAlerts != mMenuHasAlerts)
        {
            mMenuHasAlerts = hasAlerts;
            populateMenuItems(mMenuList, hasAlerts);
        }
    }
    else if (mTbrScreen.isCreated() && mTbrScreen.viewMode() == hmi_ui::TbrScreen::ViewMode::ACTIVE)
    {
        mTbrScreen.updateState(mState, SystemClock{}.now(), mAlarmOverlay.isOpen());
    }
    else if (mStatusScreen.isCreated())
    {
        mStatusScreen.update(mState);
    }
    else if (updateSettingsPages())
    {
        // Nothing else to update
    }
    else if (mSafetyLimitsScreen.isCreated())
    {
        mSafetyLimitsScreen.onStateUpdated(mState, mAlarmOverlay.isOpen());
    }
    else if (mHoldConfirmScreen.isCreated() && mPendingConfirmKind == PendingConfirmKind::SAFETY_LIMITS)
    {
        if (!mState.hasPumpState || !mState.pump.safetyLimits.isValid() ||
            !hmi_ui::SafetyLimitsScreen::limitsEqual(mState.pump.safetyLimits, mPendingSafetyLimitsBaseline))
        {
            mHoldConfirmScreen.cancelHold();
            showSafetyLimitsScreen();
        }
    }
    else if (mHoldConfirmScreen.isCreated() && mPendingConfirmKind == PendingConfirmKind::BASAL_TEMPLATE_RESET)
    {
        const uint8_t slotMask = BasalProfileTemplates::maskFor(mSelectedBasalTemplate);
        const bool canReset = mState.hasPumpState && slotMask != 0U && mBasalMenuRevision != 0U &&
                              mState.pump.basalTemplateRevision == mBasalMenuRevision &&
                              (mState.pump.configuredBasalTemplates & slotMask) != 0U &&
                              mState.pump.activeBasalTemplate != mSelectedBasalTemplate;
        if (!canReset)
        {
            mHoldConfirmScreen.cancelHold();
            if (mInputDevice != nullptr)
            {
                lv_indev_wait_release(mInputDevice);
            }
            showBasalProfilesMenu();
        }
    }
    else if (mOnBasalActivateConfirm)
    {
        const uint8_t slotMask = BasalProfileTemplates::maskFor(mSelectedBasalTemplate);
        const bool canActivate = mState.hasPumpState && slotMask != 0U && mBasalMenuRevision != 0U &&
                                 mState.pump.basalTemplateRevision == mBasalMenuRevision &&
                                 (mState.pump.configuredBasalTemplates & slotMask) != 0U &&
                                 mState.pump.activeBasalTemplate != mSelectedBasalTemplate;
        if (!canActivate)
        {
            if (mInputDevice != nullptr)
            {
                lv_indev_wait_release(mInputDevice);
            }
            showBasalProfilesMenu();
        }
    }
    else if (mOnBasalProfilesMenu && (mBasalMenuActiveTemplate != mState.pump.activeBasalTemplate ||
                                      mBasalMenuConfiguredMask != mState.pump.configuredBasalTemplates))
    {
        showBasalProfilesMenu();
    }
    else if (mOnBasalSlotMenu && (mBasalMenuActiveTemplate != mState.pump.activeBasalTemplate ||
                                  mBasalMenuConfiguredMask != mState.pump.configuredBasalTemplates ||
                                  mBasalMenuRevision != mState.pump.basalTemplateRevision))
    {
        showBasalProfilesMenu();
    }
    refreshNotifications();
}

void InsuBoxHmiDevice::clearActiveScreen()
{
    leavePairPhoneScreen();
    mAlarmOverlay.close();
    mActiveOverlayKind = ActiveOverlayKind::NONE;
    mPendingConfirmKind = PendingConfirmKind::NONE;
    mMainScreen.reset();
    mBolusScreen.reset();
    mHoldConfirmScreen.reset();
    mTbrScreen.reset();
    mBasalEditorScreen.reset();
    mSafetyLimitsScreen.reset();
    mStatusScreen.reset();
    mSettingsScreen.reset();
    mTimeScreen.reset();
    mOnMainScreen = false;
    mOnMenuScreen = false;
    mOnTherapyMenu = false;
    mOnBasalProfilesMenu = false;
    mOnBasalSlotMenu = false;
    mOnBasalActivateConfirm = false;
    mMenuHasAlerts = false;
    mPendingBasalEditorTemplate = 0U;
    mMenuList = nullptr;
    lv_obj_clean(lv_screen_active());
}

void InsuBoxHmiDevice::showMainScreen()
{
    clearActiveScreen();
    mOnMainScreen = true;

    hmi_ui::MainScreenCallbacks callbacks{};
    callbacks.userData = this;
    callbacks.onBolus = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->showBolusScreen();
        }
    };
    callbacks.onStop = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device == nullptr)
        {
            return;
        }
        if (device->mState.pump.activeMode == PumpActiveMode::DELIVERING_BOLUS)
        {
            device->showStopConfirmOverlay();
        }
        else
        {
            device->mHmiCallback.stopBolusRequest();
        }
    };
    callbacks.onMenu = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->showMenu();
        }
    };

    mMainScreen.create(lv_screen_active(), callbacks);
    mMainScreen.update(mState);
    lv_group_set_editing(lv_group_get_default(), false);
    syncKeylockOverlay();
}

void InsuBoxHmiDevice::showBolusScreen()
{
    if (mState.isBolusBlocked())
    {
        showMainScreen();
        return;
    }

    clearActiveScreen();

    hmi_ui::BolusScreenCallbacks callbacks{};
    callbacks.userData = this;
    callbacks.onNext = [](void *userData, float amountUnits) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->mPendingBolusUnits = amountUnits;
            device->showBolusConfirmScreen();
        }
    };
    callbacks.onCancel = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->showMainScreen();
        }
    };

    mBolusScreen.create(lv_screen_active(), mState, callbacks);
}

void InsuBoxHmiDevice::openHoldConfirm(PendingConfirmKind kind, const hmi_ui::HoldConfirmConfig &config,
                                       void (*onConfirmed)(InsuBoxHmiDevice *), void (*onCancel)(InsuBoxHmiDevice *))
{
    clearActiveScreen();
    mPendingConfirmKind = kind;
    mPendingConfirmAction = onConfirmed;
    mPendingCancelAction = onCancel;

    hmi_ui::HoldConfirmCallbacks callbacks{};
    callbacks.userData = this;
    callbacks.isEnterStillHeld = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        return device != nullptr && device->mWakeFilter.isEnterHeldContinuously();
    };
    callbacks.onConfirmed = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device == nullptr)
        {
            return;
        }
        device->mWakeFilter.swallowUntilRelease();
        if (device->mInputDevice != nullptr)
        {
            lv_indev_wait_release(device->mInputDevice);
        }
        if (device->mPendingConfirmAction != nullptr)
        {
            device->mPendingConfirmAction(device);
        }
    };
    callbacks.onCancel = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr && device->mPendingCancelAction != nullptr)
        {
            device->mPendingCancelAction(device);
        }
    };

    mHoldConfirmScreen.create(lv_screen_active(), config, callbacks);
}

void InsuBoxHmiDevice::showBolusConfirmScreen()
{
    if (mState.isBolusBlocked())
    {
        showMainScreen();
        return;
    }

    char titleBuf[32];
    snprintf(titleBuf, sizeof(titleBuf), "Bolus %.2f U", static_cast<double>(mPendingBolusUnits));

    hmi_ui::HoldConfirmConfig config{};
    config.title = titleBuf;
    config.subtitle = "Hold ENTER 1.5s to deliver";
    config.tone = hmi_ui::HoldConfirmTone::NORMAL;

    openHoldConfirm(
        PendingConfirmKind::BOLUS, config,
        [](InsuBoxHmiDevice *device) {
            if (device->mState.isBolusBlocked())
            {
                LOG_WRN("Bolus confirmation rejected due to active lockout/critical alarm");
                device->showMainScreen();
                return;
            }
            const time_t now = SystemClock{}.now();
            LOG_INF("Bolus confirmed: %.2f U, time: %lld", static_cast<double>(device->mPendingBolusUnits),
                    static_cast<long long>(now));
            device->mHmiCallback.bolusRequest(device->mPendingBolusUnits, now);
            device->showMainScreen();
        },
        [](InsuBoxHmiDevice *device) { device->showBolusScreen(); });
}

void InsuBoxHmiDevice::showPrimeConfirmScreen()
{
    hmi_ui::HoldConfirmConfig config{};
    config.title = "Prime Pump";
    config.subtitle = "Disconnect infusion set!";
    config.tone = hmi_ui::HoldConfirmTone::WARNING;

    openHoldConfirm(
        PendingConfirmKind::PRIME, config,
        [](InsuBoxHmiDevice *device) {
            LOG_INF("Prime pump confirmed from HMI");
            device->mHmiCallback.primeRequest();
            device->showMainScreen();
        },
        [](InsuBoxHmiDevice *device) { device->showReservoirChangeMenu(); });
}

void InsuBoxHmiDevice::showCalibrateConfirmScreen()
{
    hmi_ui::HoldConfirmConfig config{};
    config.title = "Calibrate Sensor";
    config.subtitle = "Remove reservoir first!";
    config.tone = hmi_ui::HoldConfirmTone::WARNING;

    openHoldConfirm(
        PendingConfirmKind::CALIBRATE, config,
        [](InsuBoxHmiDevice *device) {
            LOG_INF("Sensor calibration confirmed from HMI");
            device->mHmiCallback.calibrateRequest();
            device->showMainScreen();
        },
        [](InsuBoxHmiDevice *device) { device->showReservoirChangeMenu(); });
}

void InsuBoxHmiDevice::showStorageResetConfirmScreen()
{
    hmi_ui::HoldConfirmConfig config{};
    config.title = "Reset Storage Fault";
    config.subtitle = "Resets bad data; check limits";
    config.tone = hmi_ui::HoldConfirmTone::DANGER;

    openHoldConfirm(
        PendingConfirmKind::STORAGE_RESET, config,
        [](InsuBoxHmiDevice *device) {
            LOG_WRN("Storage fault reset confirmed from HMI");
            device->mHmiCallback.storageFaultResetRequest();
            device->showMainScreen();
        },
        [](InsuBoxHmiDevice *device) { device->showAlarmsRecoveryMenu(); });
}

void InsuBoxHmiDevice::showOcclusionClearConfirmScreen()
{
    hmi_ui::HoldConfirmConfig config{};
    config.title = "Clear Occlusion";
    config.subtitle = "Disconnect & inspect set!";
    config.tone = hmi_ui::HoldConfirmTone::DANGER;

    openHoldConfirm(
        PendingConfirmKind::OCCLUSION_CLEAR, config,
        [](InsuBoxHmiDevice *device) {
            LOG_WRN("Occlusion fault clear confirmed from HMI");
            device->mHmiCallback.clearOcclusionFaultRequest();
            device->showMainScreen();
        },
        [](InsuBoxHmiDevice *device) { device->showAlarmsRecoveryMenu(); });
}

void InsuBoxHmiDevice::showHardwareClearConfirmScreen()
{
    hmi_ui::HoldConfirmConfig config{};
    config.title = "Clear Hardware Fault";
    config.subtitle = "Inspect plunger & drive!";
    config.tone = hmi_ui::HoldConfirmTone::DANGER;

    openHoldConfirm(
        PendingConfirmKind::HARDWARE_CLEAR, config,
        [](InsuBoxHmiDevice *device) {
            LOG_WRN("Hardware fault clear confirmed from HMI");
            device->mHmiCallback.clearHardwareFaultRequest();
            device->showMainScreen();
        },
        [](InsuBoxHmiDevice *device) { device->showAlarmsRecoveryMenu(); });
}

void InsuBoxHmiDevice::showMagneticClearConfirmScreen()
{
    hmi_ui::HoldConfirmConfig config{};
    config.title = "Clear Magnetic Fault";
    config.subtitle = "Move away from magnet!";
    config.tone = hmi_ui::HoldConfirmTone::DANGER;

    openHoldConfirm(
        PendingConfirmKind::MAGNETIC_CLEAR, config,
        [](InsuBoxHmiDevice *device) {
            LOG_WRN("Magnetic fault clear confirmed from HMI");
            device->mHmiCallback.clearMagneticFaultRequest();
            device->showMainScreen();
        },
        [](InsuBoxHmiDevice *device) { device->showAlarmsRecoveryMenu(); });
}

lv_obj_t *InsuBoxHmiDevice::createMenuPage(const char *title, lv_event_cb_t backCb)
{
    if (title == nullptr || backCb == nullptr)
    {
        LOG_ERR("Invalid menu page arguments");
        return nullptr;
    }

    clearActiveScreen();

    lv_obj_t *root = hmi_ui::createPageRoot(lv_screen_active());
    lv_obj_t *counter = nullptr;
    hmi_ui::createSettingsHeader(root, this, title, backCb, nullptr, &counter);
    lv_obj_t *list = hmi_ui::createScrollList(root, counter);

    lv_group_set_editing(lv_group_get_default(), false);
    return list;
}

lv_obj_t *InsuBoxHmiDevice::addMenuItem(lv_obj_t *list, const char *text, lv_event_cb_t clickCb, bool hasSubmenu,
                                        void *userData, bool danger)
{
    if (list == nullptr || text == nullptr || clickCb == nullptr)
    {
        LOG_ERR("Invalid menu item arguments");
        return nullptr;
    }

    return hmi_ui::addSettingsRow(list, (userData != nullptr) ? userData : this, text,
                                  hasSubmenu ? LV_SYMBOL_RIGHT : nullptr, clickCb, nullptr, false, danger);
}

bool InsuBoxHmiDevice::hasMenuAlerts() const
{
    return (mState.pump.annunciations.activeAnnunciationCount > 0U) ||
           (mState.hasPumpState &&
            (mState.pump.clockJumpLatched || mState.pump.faultLockout || !mState.pump.timeZone.isValid()));
}

void InsuBoxHmiDevice::populateMenuItems(lv_obj_t *list, bool hasAlerts)
{
    if (list == nullptr)
    {
        return;
    }

    lv_obj_clean(list);

    lv_obj_t *alarmsItem = nullptr;
    if (hasAlerts)
    {
        alarmsItem = addMenuItem(
            list, "Alerts & Recovery (!)",
            [](lv_event_t *e) {
                auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
                if (device != nullptr)
                {
                    device->showAlarmsRecoveryMenu();
                }
            },
            true, nullptr, true);
    }

    lv_obj_t *therapyItem = addMenuItem(
        list, "Therapy",
        [](lv_event_t *e) {
            auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
            if (device != nullptr)
            {
                device->showTherapyMenu();
            }
        },
        true);

    addMenuItem(
        list, "Reservoir",
        [](lv_event_t *e) {
            auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
            if (device != nullptr)
            {
                device->showReservoirChangeMenu();
            }
        },
        true);

    addMenuItem(
        list, "Status",
        [](lv_event_t *e) {
            auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
            if (device != nullptr)
            {
                device->showStatusScreen();
            }
        },
        true);

    addMenuItem(
        list, "Settings",
        [](lv_event_t *e) {
            auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
            if (device != nullptr)
            {
                device->showSettingsScreen();
            }
        },
        true);

    lv_obj_t *focusItem = (hasAlerts && alarmsItem != nullptr) ? alarmsItem : therapyItem;
    if (focusItem != nullptr)
    {
        lv_group_focus_obj(focusItem);
        hmi_ui::updateListCounterForRow(focusItem);
    }
}

void InsuBoxHmiDevice::showMenu()
{
    lv_obj_t *list = createMenuPage("Menu", [](lv_event_t *e) {
        auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
        if (device != nullptr)
        {
            device->showMainScreen();
        }
    });
    if (list == nullptr)
    {
        return;
    }

    mOnMenuScreen = true;
    mMenuList = list;
    mMenuHasAlerts = hasMenuAlerts();
    populateMenuItems(list, mMenuHasAlerts);
}

void InsuBoxHmiDevice::showTherapyMenu()
{
    lv_obj_t *list = createMenuPage("Therapy", [](lv_event_t *e) {
        auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
        if (device != nullptr)
        {
            device->showMenu();
        }
    });
    if (list == nullptr)
    {
        return;
    }

    const bool stopped = mState.pump.therapyStopped;
    mOnTherapyMenu = true;
    mTherapyMenuStopped = stopped;
    mSelectedBasalTemplate = 0U;
    lv_obj_t *resumeItem = stopped ? addTherapyStateItem(list) : nullptr;

    const bool tbrActive = mState.hasPumpState && mState.pump.activeTbr.active;
    lv_obj_t *tbrItem = addMenuItem(
        list, tbrActive ? "Temp Basal (Active)" : "Temp Basal",
        [](lv_event_t *e) {
            auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
            if (device != nullptr)
            {
                device->showTbrScreen();
            }
        },
        true);

    addMenuItem(
        list, "Basal Schedule",
        [](lv_event_t *e) {
            auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
            if (device != nullptr)
            {
                device->showBasalProfilesMenu();
            }
        },
        true);

    addMenuItem(
        list, "Safety Limits",
        [](lv_event_t *e) {
            auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
            if (device != nullptr)
            {
                device->showSafetyLimitsScreen();
            }
        },
        true);

    if (!stopped)
    {
        (void)addTherapyStateItem(list);
    }

    lv_obj_t *firstItem = stopped ? resumeItem : tbrItem;
    if (firstItem != nullptr)
    {
        lv_group_focus_obj(firstItem);
        hmi_ui::updateListCounterForRow(firstItem);
    }
}

lv_obj_t *InsuBoxHmiDevice::addTherapyStateItem(lv_obj_t *list)
{
    return addMenuItem(
        list, mState.pump.therapyStopped ? "Resume Therapy" : "Stop Therapy",
        [](lv_event_t *e) {
            auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
            if (device != nullptr)
            {
                device->showTherapyConfirmScreen(!device->mState.pump.therapyStopped);
            }
        },
        true, nullptr, !mState.pump.therapyStopped);
}

void InsuBoxHmiDevice::showTherapyConfirmScreen(bool stop)
{
    mPendingTherapyStop = stop;

    hmi_ui::HoldConfirmConfig config{};
    config.title = stop ? "Stop Therapy" : "Resume Therapy";
    config.subtitle = stop ? "No insulin until you resume" : "Insulin starts again";
    config.tone = stop ? hmi_ui::HoldConfirmTone::DANGER : hmi_ui::HoldConfirmTone::NORMAL;

    openHoldConfirm(
        PendingConfirmKind::THERAPY, config,
        [](InsuBoxHmiDevice *device) {
            LOG_INF("Therapy %s confirmed from HMI", device->mPendingTherapyStop ? "stop" : "resume");
            if (device->mPendingTherapyStop)
            {
                device->mHmiCallback.stopTherapyRequest();
            }
            else
            {
                device->mHmiCallback.resumeTherapyRequest();
            }
            device->showMainScreen();
        },
        [](InsuBoxHmiDevice *device) { device->showTherapyMenu(); });
}

void InsuBoxHmiDevice::showTbrScreen()
{
    clearActiveScreen();

    hmi_ui::TbrScreenCallbacks callbacks{};
    callbacks.userData = this;
    callbacks.onStartTbr = [](void *userData, float rateUph, uint16_t durationMinutes) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device == nullptr)
        {
            return;
        }
        LOG_INF("Temp basal confirmed: %.2f U/h for %u min", static_cast<double>(rateUph),
                static_cast<unsigned>(durationMinutes));
        device->mHmiCallback.tempBasalRequest(rateUph, durationMinutes, SystemClock{}.now());
        device->showMainScreen();
    };
    callbacks.onCancelTbr = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            LOG_INF("Temp basal cancel confirmed from HMI");
            device->mHmiCallback.cancelTempBasalRequest();
            device->showMainScreen();
        }
    };
    callbacks.onClose = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->showTherapyMenu();
        }
    };

    mTbrScreen.create(lv_screen_active(), mState, SystemClock{}.now(), callbacks);
}

void InsuBoxHmiDevice::showBasalProfilesMenu()
{
    if (!mState.hasPumpState)
    {
        return;
    }

    lv_obj_t *list = createMenuPage("Basal Profiles", [](lv_event_t *e) {
        auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
        if (device != nullptr)
        {
            device->showTherapyMenu();
        }
    });
    if (list == nullptr)
    {
        return;
    }
    mOnBasalProfilesMenu = true;
    mBasalMenuActiveTemplate = mState.pump.activeBasalTemplate;
    mBasalMenuConfiguredMask = mState.pump.configuredBasalTemplates;

    lv_obj_t *focusItem = nullptr;
    for (uint8_t slot = 1U; slot <= BasalProfileTemplates::COUNT; ++slot)
    {
        const bool isActive = (slot == mState.pump.activeBasalTemplate);
        const bool configured = (mState.pump.configuredBasalTemplates & BasalProfileTemplates::maskFor(slot)) != 0U;
        char label[28];
        if (isActive)
        {
            snprintf(label, sizeof(label), "Profile %u (Active)", static_cast<unsigned>(slot));
        }
        else if (configured)
        {
            snprintf(label, sizeof(label), "Profile %u", static_cast<unsigned>(slot));
        }
        else
        {
            snprintf(label, sizeof(label), "Profile %u (Empty)", static_cast<unsigned>(slot));
        }

        lv_obj_t *row = addMenuItem(
            list, label,
            [](lv_event_t *e) {
                auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
                auto *btn = static_cast<lv_obj_t *>(lv_event_get_target(e));
                if (device != nullptr && btn != nullptr)
                {
                    const uint8_t chosen = static_cast<uint8_t>(reinterpret_cast<uintptr_t>(lv_obj_get_user_data(btn)));
                    device->handleBasalProfileSelected(chosen);
                }
            },
            true);
        if (row != nullptr)
        {
            lv_obj_set_user_data(row, reinterpret_cast<void *>(static_cast<uintptr_t>(slot)));
            if (focusItem == nullptr || slot == mSelectedBasalTemplate)
            {
                focusItem = row;
            }
        }
    }

    if (focusItem != nullptr)
    {
        lv_group_focus_obj(focusItem);
        hmi_ui::updateListCounterForRow(focusItem);
    }
}

void InsuBoxHmiDevice::handleBasalProfileSelected(uint8_t templateNumber)
{
    if (!mState.hasPumpState || !BasalProfileTemplates::isValidTemplateNumber(templateNumber))
    {
        return;
    }

    mSelectedBasalTemplate = templateNumber;
    const bool configured =
        (mState.pump.configuredBasalTemplates & BasalProfileTemplates::maskFor(templateNumber)) != 0U;
    if (!configured)
    {
        startNewBasalTemplateEditor(templateNumber);
        return;
    }
    if (templateNumber == mState.pump.activeBasalTemplate)
    {
        mPendingBasalEditorTemplate = templateNumber;
        mHmiCallback.basalTemplateReadRequest(templateNumber);
        return;
    }
    showBasalSlotMenu(templateNumber);
}

void InsuBoxHmiDevice::showBasalSlotMenu(uint8_t templateNumber)
{
    if (!mState.hasPumpState || !BasalProfileTemplates::isValidTemplateNumber(templateNumber))
    {
        return;
    }

    const bool isActive = (templateNumber == mState.pump.activeBasalTemplate);
    const bool configured =
        (mState.pump.configuredBasalTemplates & BasalProfileTemplates::maskFor(templateNumber)) != 0U;

    char title[28];
    snprintf(title, sizeof(title), isActive ? "Profile %u (Active)" : "Profile %u",
             static_cast<unsigned>(templateNumber));

    lv_obj_t *list = createMenuPage(title, [](lv_event_t *e) {
        auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
        if (device != nullptr)
        {
            device->showBasalProfilesMenu();
        }
    });
    if (list == nullptr)
    {
        return;
    }
    mOnBasalSlotMenu = true;
    mSelectedBasalTemplate = templateNumber;
    mBasalMenuActiveTemplate = mState.pump.activeBasalTemplate;
    mBasalMenuConfiguredMask = mState.pump.configuredBasalTemplates;
    mBasalMenuRevision = mState.pump.basalTemplateRevision;

    lv_obj_t *firstItem = nullptr;
    if (!configured)
    {
        firstItem = addMenuItem(
            list, "Create",
            [](lv_event_t *e) {
                auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
                if (device != nullptr)
                {
                    device->startNewBasalTemplateEditor(device->mSelectedBasalTemplate);
                }
            },
            true);
    }
    else
    {
        firstItem = addMenuItem(
            list, "Edit",
            [](lv_event_t *e) {
                auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
                if (device != nullptr && device->mState.hasPumpState &&
                    BasalProfileTemplates::isValidTemplateNumber(device->mSelectedBasalTemplate))
                {
                    device->mPendingBasalEditorTemplate = device->mSelectedBasalTemplate;
                    device->mHmiCallback.basalTemplateReadRequest(device->mSelectedBasalTemplate);
                }
            },
            true);

        if (!isActive)
        {
            addMenuItem(
                list, "Activate",
                [](lv_event_t *e) {
                    auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
                    if (device != nullptr)
                    {
                        device->showBasalTemplateActivateConfirmScreen(device->mSelectedBasalTemplate);
                    }
                },
                true);
            addMenuItem(
                list, "Reset",
                [](lv_event_t *e) {
                    auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
                    if (device != nullptr)
                    {
                        device->showBasalTemplateResetConfirmScreen(device->mSelectedBasalTemplate);
                    }
                },
                true, nullptr, true);
        }
    }

    if (firstItem != nullptr)
    {
        lv_group_focus_obj(firstItem);
        hmi_ui::updateListCounterForRow(firstItem);
    }
}

void InsuBoxHmiDevice::startNewBasalTemplateEditor(uint8_t templateNumber)
{
    if (!mState.hasPumpState || mState.pump.basalTemplateRevision == 0U ||
        !BasalProfileTemplates::isValidTemplateNumber(templateNumber))
    {
        return;
    }
    mSelectedBasalTemplate = templateNumber;
    BasalProfile emptyProfile{};
    emptyProfile.segmentCount = 1U;
    emptyProfile.segments[0] = BasalSegment{0U, 0.0f};
    openBasalEditorScreen(emptyProfile, templateNumber, mState.pump.basalTemplateRevision);
}

void InsuBoxHmiDevice::showBasalTemplateActivateConfirmScreen(uint8_t templateNumber)
{
    const uint8_t slotMask = BasalProfileTemplates::maskFor(templateNumber);
    if (!mState.hasPumpState || slotMask == 0U || mBasalMenuRevision == 0U ||
        mState.pump.basalTemplateRevision != mBasalMenuRevision ||
        (mState.pump.configuredBasalTemplates & slotMask) == 0U || mState.pump.activeBasalTemplate == templateNumber)
    {
        return;
    }

    clearActiveScreen();
    mOnBasalActivateConfirm = true;
    mSelectedBasalTemplate = templateNumber;

    lv_obj_t *root = hmi_ui::createPageRoot(lv_screen_active());
    lv_obj_set_layout(root, LV_LAYOUT_NONE);
    char titleBuf[28];
    snprintf(titleBuf, sizeof(titleBuf), "Activate Profile %u?", static_cast<unsigned>(templateNumber));
    lv_obj_t *title = lv_label_create(root);
    lv_label_set_text(title, titleBuf);
    lv_obj_set_style_text_font(title, hmi_ui::fontSm(), LV_PART_MAIN);
    lv_obj_set_style_text_color(title, hmi_ui::colorViolet(), LV_PART_MAIN);
    lv_obj_set_pos(title, 8, 6);

    char summaryBuf[32];
    if (BasalProfileTemplates::isValidTemplateNumber(mState.pump.activeBasalTemplate))
    {
        snprintf(summaryBuf, sizeof(summaryBuf), "Replaces Profile %u",
                 static_cast<unsigned>(mState.pump.activeBasalTemplate));
    }
    else
    {
        snprintf(summaryBuf, sizeof(summaryBuf), "Sets active schedule");
    }
    lv_obj_t *summary = lv_label_create(root);
    lv_label_set_text(summary, summaryBuf);
    lv_obj_set_style_text_font(summary, hmi_ui::fontSm(), LV_PART_MAIN);
    lv_obj_set_style_text_color(summary, hmi_ui::colorTextPrimary(), LV_PART_MAIN);
    lv_obj_set_pos(summary, 8, 28);

    lv_obj_t *hint = lv_label_create(root);
    lv_label_set_text(hint, "Click Activate to confirm");
    lv_obj_set_style_text_font(hint, hmi_ui::fontXs(), LV_PART_MAIN);
    lv_obj_set_style_text_color(hint, hmi_ui::colorTextMuted(), LV_PART_MAIN);
    lv_obj_set_pos(hint, 8, 54);

    lv_obj_t *activateBtn = hmi_ui::createActionBtn(
        root, "Activate", false, hmi_ui::ACTION_COL_X, hmi_ui::ACTION_TOP_Y, hmi_ui::ACTION_BTN_WIDTH,
        hmi_ui::ACTION_BTN_HEIGHT,
        [](lv_event_t *e) {
            auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
            if (device != nullptr && device->mBasalMenuRevision != 0U &&
                BasalProfileTemplates::isValidTemplateNumber(device->mSelectedBasalTemplate))
            {
                device->mHmiCallback.basalTemplateActivateRequest(device->mSelectedBasalTemplate,
                                                                  device->mBasalMenuRevision);
                device->showBasalProfilesMenu();
            }
        },
        this);

    hmi_ui::createActionBtn(
        root, "Back", false, hmi_ui::ACTION_COL_X, hmi_ui::ACTION_BOT_Y, hmi_ui::ACTION_BTN_WIDTH,
        hmi_ui::ACTION_BTN_HEIGHT,
        [](lv_event_t *e) {
            auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
            if (device != nullptr)
            {
                device->showBasalSlotMenu(device->mSelectedBasalTemplate);
            }
        },
        this);

    if (activateBtn != nullptr)
    {
        lv_group_focus_obj(activateBtn);
        lv_group_set_editing(lv_group_get_default(), false);
    }
}

void InsuBoxHmiDevice::showBasalTemplateResetConfirmScreen(uint8_t templateNumber)
{
    const uint8_t slotMask = BasalProfileTemplates::maskFor(templateNumber);
    if (!mState.hasPumpState || slotMask == 0U || mBasalMenuRevision == 0U ||
        mState.pump.basalTemplateRevision != mBasalMenuRevision ||
        (mState.pump.configuredBasalTemplates & slotMask) == 0U || mState.pump.activeBasalTemplate == templateNumber)
    {
        return;
    }

    mSelectedBasalTemplate = templateNumber;
    snprintf(mPendingBasalResetTitle, sizeof(mPendingBasalResetTitle), "Reset Profile %u",
             static_cast<unsigned>(templateNumber));

    hmi_ui::HoldConfirmConfig config{};
    config.title = mPendingBasalResetTitle;
    config.subtitle = "Clears saved schedule";
    config.tone = hmi_ui::HoldConfirmTone::DANGER;

    openHoldConfirm(
        PendingConfirmKind::BASAL_TEMPLATE_RESET, config,
        [](InsuBoxHmiDevice *device) {
            LOG_INF("Basal profile %u reset confirmed from HMI", static_cast<unsigned>(device->mSelectedBasalTemplate));
            device->mHmiCallback.basalTemplateResetRequest(device->mSelectedBasalTemplate, device->mBasalMenuRevision);
            device->showBasalProfilesMenu();
        },
        [](InsuBoxHmiDevice *device) { device->showBasalSlotMenu(device->mSelectedBasalTemplate); });
}

void InsuBoxHmiDevice::onBasalTemplateView(const BasalTemplateView &view)
{
    if ((!mOnBasalSlotMenu && !mOnBasalProfilesMenu) || mActiveOverlayKind != ActiveOverlayKind::NONE ||
        mPendingBasalEditorTemplate == 0U || view.templateNumber != mPendingBasalEditorTemplate)
    {
        return;
    }
    mPendingBasalEditorTemplate = 0U;
    if (!view.accepted || view.revision == 0U || !BasalProfileTemplates::isValidTemplateNumber(view.templateNumber))
    {
        return;
    }
    openBasalEditorScreen(view.profile, view.templateNumber, view.revision);
}

void InsuBoxHmiDevice::openBasalEditorScreen(const BasalProfile &profile, uint8_t templateNumber,
                                             uint32_t expectedRevision)
{
    clearActiveScreen();

    hmi_ui::BasalEditorCallbacks callbacks{};
    callbacks.userData = this;
    callbacks.onSave = [](void *userData, const BasalProfile &savedProfile, uint8_t savedTemplate,
                          uint32_t savedRevision) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            LOG_INF("Basal schedule save confirmed (%u segments)", static_cast<unsigned>(savedProfile.segmentCount));
            device->mHmiCallback.basalProfileUpdateRequest(savedProfile, savedTemplate, savedRevision);
            device->showBasalProfilesMenu();
        }
    };
    callbacks.onClose = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device == nullptr)
        {
            return;
        }
        const uint8_t slot = device->mSelectedBasalTemplate;
        const uint8_t slotMask = BasalProfileTemplates::maskFor(slot);
        const bool hasSlotMenu = device->mState.hasPumpState && slotMask != 0U &&
                                 (device->mState.pump.configuredBasalTemplates & slotMask) != 0U &&
                                 device->mState.pump.activeBasalTemplate != slot;
        if (hasSlotMenu)
        {
            device->showBasalSlotMenu(slot);
        }
        else
        {
            device->showBasalProfilesMenu();
        }
    };

    mBasalEditorScreen.create(lv_screen_active(), mState, profile, templateNumber, expectedRevision, callbacks);
}

void InsuBoxHmiDevice::showSafetyLimitsScreen()
{
    clearActiveScreen();

    hmi_ui::SafetyLimitsScreenCallbacks callbacks{};
    callbacks.userData = this;
    callbacks.onSaveLimits = [](void *userData, const SafetyLimits &limits) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            LOG_INF("Safety limits update confirmed from HMI (profile=%u)", static_cast<unsigned>(limits.patientType));
            device->mHmiCallback.safetyLimitsUpdateRequest(limits);
            device->showMainScreen();
        }
    };
    callbacks.onRequestHoldConfirm = [](void *userData, const SafetyLimits &limits) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->showSafetyLimitsHoldConfirmScreen(limits);
        }
    };
    callbacks.onClose = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->showTherapyMenu();
        }
    };

    mSafetyLimitsScreen.create(lv_screen_active(), mState, callbacks);
}

void InsuBoxHmiDevice::showSafetyLimitsHoldConfirmScreen(const SafetyLimits &limits)
{
    if (!mState.hasPumpState || !mState.pump.safetyLimits.isValid())
    {
        showSafetyLimitsScreen();
        return;
    }
    mPendingSafetyLimits = limits;
    mPendingSafetyLimitsBaseline = mState.pump.safetyLimits;

    char subtitleBuf[48];
    snprintf(subtitleBuf, sizeof(subtitleBuf), "%s B:%.1f R:%.1f 1h:%.1f",
             hmi_ui::SafetyLimitsScreen::patientTypeLabel(limits.patientType),
             static_cast<double>(limits.maxSingleBolusUnits), static_cast<double>(limits.maxBasalRateUph),
             static_cast<double>(limits.maxHourlyDeliveryUnits));

    hmi_ui::HoldConfirmConfig config{};
    config.title = "Raise Safety Limits?";
    config.subtitle = subtitleBuf;
    config.tone = hmi_ui::HoldConfirmTone::WARNING;
    config.holdDurationMs = hmi_ui::HoldConfirmScreen::DEFAULT_HOLD_DURATION_MS;

    openHoldConfirm(
        PendingConfirmKind::SAFETY_LIMITS, config,
        [](InsuBoxHmiDevice *device) {
            LOG_WRN("Raised safety limits confirmed from HMI (profile=%u)",
                    static_cast<unsigned>(device->mPendingSafetyLimits.patientType));
            device->mHmiCallback.safetyLimitsUpdateRequest(device->mPendingSafetyLimits);
            device->showMainScreen();
        },
        [](InsuBoxHmiDevice *device) { device->showSafetyLimitsScreen(); });
}

void InsuBoxHmiDevice::showStatusScreen()
{
    clearActiveScreen();

    hmi_ui::StatusScreenCallbacks callbacks{};
    callbacks.userData = this;
    callbacks.onClose = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->showMenu();
        }
    };

    mStatusScreen.create(lv_screen_active(), mState, callbacks);
}

void InsuBoxHmiDevice::showSettingsScreen()
{
    clearActiveScreen();

    hmi_ui::SettingsScreenCallbacks callbacks{};
    callbacks.userData = this;
    callbacks.onOpenPairPhone = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->showPairPhoneScreen();
        }
    };
    callbacks.onOpenTime = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->showTimeScreen();
        }
    };
    callbacks.onEnterUpdateMode = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            LOG_INF("USB update mode confirmed from HMI");
            device->mHmiCallback.enterUpdateModeRequest();
        }
    };
    callbacks.onSetHmiChimesMuted = [](void *userData, bool muted) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->mHmiCallback.setHmiChimesMuted(muted);
        }
    };
    callbacks.onSetDisplayTimeout = [](void *userData, uint16_t timeoutSec) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->mHmiCallback.setDisplayTimeoutSec(timeoutSec);
        }
    };
    callbacks.onClose = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->showMenu();
        }
    };

    mSettingsScreen.create(lv_screen_active(), mState, callbacks);
}

void InsuBoxHmiDevice::showTimeScreen()
{
    openTimeScreen(static_cast<uint8_t>(hmi_ui::TimeScreen::ViewMode::MENU), [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->showSettingsScreen();
        }
    });
}

void InsuBoxHmiDevice::showTimeZoneScreen()
{
    openTimeScreen(static_cast<uint8_t>(hmi_ui::TimeScreen::ViewMode::REGION), [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->showMainScreen();
        }
    });
}

void InsuBoxHmiDevice::showPhoneZoneScreen()
{
    openTimeScreen(static_cast<uint8_t>(hmi_ui::TimeScreen::ViewMode::PHONE_ZONE), [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->showMainScreen();
        }
    });
}

void InsuBoxHmiDevice::openTimeScreen(uint8_t firstView, void (*onClose)(void *userData))
{
    clearActiveScreen();

    hmi_ui::TimeScreenCallbacks callbacks{};
    callbacks.userData = this;
    callbacks.onSetDateTime = [](void *userData, time_t utc) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            LOG_INF("Date and time set from HMI: %lld", static_cast<long long>(utc));
            device->mHmiCallback.setDateTimeRequest(utc);
        }
    };
    callbacks.onSetTimeZone = [](void *userData, const TimeZoneSetting &setting) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->mHmiCallback.setTimeZoneRequest(setting);
        }
    };
    callbacks.onSetConfirmPhoneZone = [](void *userData, bool confirm) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->mHmiCallback.setConfirmPhoneTimeZoneRequest(confirm);
        }
    };
    callbacks.onClose = onClose;

    mTimeScreen.create(lv_screen_active(), mState, SystemClock{}.now(), callbacks,
                       static_cast<hmi_ui::TimeScreen::ViewMode>(firstView));
}

void InsuBoxHmiDevice::showReservoirChangeMenu()
{
    lv_obj_t *list = createMenuPage("Reservoir", [](lv_event_t *e) {
        auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
        if (device != nullptr)
        {
            device->showMenu();
        }
    });
    if (list == nullptr)
    {
        return;
    }

    lv_obj_t *retractItem = addMenuItem(list, "Retract Plunger", [](lv_event_t *e) {
        LOG_DBG("Retract plunger requested from HMI");
        auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
        if (device != nullptr)
        {
            device->mHmiCallback.retractRequest();
            device->showMainScreen();
        }
    });

    addMenuItem(
        list, "Prime Pump",
        [](lv_event_t *e) {
            auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
            if (device != nullptr)
            {
                device->showPrimeConfirmScreen();
            }
        },
        true);

    addMenuItem(
        list, "Calibrate Sensor",
        [](lv_event_t *e) {
            auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
            if (device == nullptr)
            {
                return;
            }
            if (!device->mState.hasPumpState || !device->mState.pump.plungerRetracted)
            {
                device->showRejectionOverlay(SafetyRejectionEvent{SafetyRejectReason::PLUNGER_NOT_RETRACTED, 0.0f});
                return;
            }
            device->showCalibrateConfirmScreen();
        },
        true);

    if (retractItem != nullptr)
    {
        lv_group_focus_obj(retractItem);
        hmi_ui::updateListCounterForRow(retractItem);
    }
}

void InsuBoxHmiDevice::showAlarmsRecoveryMenu()
{
    lv_obj_t *list = createMenuPage("Alerts & Recovery", [](lv_event_t *e) {
        auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
        if (device != nullptr)
        {
            device->showMenu();
        }
    });
    if (list == nullptr)
    {
        return;
    }

    lv_obj_t *firstItem = nullptr;
    addRecoveryMenuItems(list, firstItem);
    addActiveAlarmMenuItems(list, firstItem);

    if (firstItem == nullptr)
    {
        firstItem = addMenuItem(list, "No active alarms", [](lv_event_t *e) {
            auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
            if (device != nullptr)
            {
                device->showMenu();
            }
        });
    }

    if (firstItem != nullptr)
    {
        lv_group_focus_obj(firstItem);
        hmi_ui::updateListCounterForRow(firstItem);
    }
}

void InsuBoxHmiDevice::addRecoveryMenuItems(lv_obj_t *list, lv_obj_t *&firstItem)
{
    if (!mState.hasPumpState)
    {
        return;
    }

    auto track = [&firstItem](lv_obj_t *item) {
        if (firstItem == nullptr)
        {
            firstItem = item;
        }
    };

    if (!mState.pump.timeZone.isValid())
    {
        track(addMenuItem(
            list, "Set Time Zone",
            [](lv_event_t *e) {
                auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
                if (device != nullptr)
                {
                    device->showTimeZoneScreen();
                }
            },
            true));
    }

    if (mState.pump.clockJumpLatched)
    {
        track(addMenuItem(list, "Acknowledge Clock Jump", [](lv_event_t *e) {
            auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
            if (device != nullptr)
            {
                device->mHmiCallback.clockJumpAcknowledgeRequest();
                device->showMainScreen();
            }
        }));
    }

    if ((mState.pump.faultLockoutMask & FaultLockoutFlags::OCCLUSION) != 0U)
    {
        track(addMenuItem(
            list, "Clear Occlusion Fault",
            [](lv_event_t *e) {
                auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
                if (device != nullptr)
                {
                    device->showOcclusionClearConfirmScreen();
                }
            },
            true));
    }

    if ((mState.pump.faultLockoutMask & FaultLockoutFlags::HARDWARE) != 0U)
    {
        track(addMenuItem(
            list, "Clear Hardware Fault",
            [](lv_event_t *e) {
                auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
                if (device != nullptr)
                {
                    device->showHardwareClearConfirmScreen();
                }
            },
            true));
    }

    if ((mState.pump.faultLockoutMask & FaultLockoutFlags::MAGNETIC) != 0U)
    {
        track(addMenuItem(
            list, "Clear Magnetic Fault",
            [](lv_event_t *e) {
                auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
                if (device != nullptr)
                {
                    device->showMagneticClearConfirmScreen();
                }
            },
            true));
    }

    const bool storageFaultLatched =
        (mState.pump.faultLockoutMask & FaultLockoutFlags::STORAGE) != 0U ||
        (mState.pump.faultLockout && mState.pump.faultLockoutMask == FaultLockoutFlags::NONE);
    if (storageFaultLatched)
    {
        track(addMenuItem(
            list, "Reset Storage Fault",
            [](lv_event_t *e) {
                auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
                if (device != nullptr)
                {
                    device->showStorageResetConfirmScreen();
                }
            },
            true));
    }
}

void InsuBoxHmiDevice::addActiveAlarmMenuItems(lv_obj_t *list, lv_obj_t *&firstItem)
{
    for (uint8_t i = 0U; i < mState.pump.annunciations.activeAnnunciationCount; ++i)
    {
        mMenuAlarmTypes[i] = mState.pump.annunciations.activeAnnunciations[i];
        const AlarmMetadata meta = hmi_policy::getAlarmMetadata(mMenuAlarmTypes[i]);
        char labelBuf[40];
        snprintf(labelBuf, sizeof(labelBuf), "%s%s", meta.title,
                 mState.pump.annunciations.annunciationAcknowledged[i] ? " (ack)" : "");

        lv_obj_t *item = addMenuItem(list, labelBuf, [](lv_event_t *e) {
            auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
            auto *btn = static_cast<lv_obj_t *>(lv_event_get_target(e));
            if (device == nullptr || btn == nullptr)
            {
                return;
            }
            const auto idx = reinterpret_cast<uintptr_t>(lv_obj_get_user_data(btn));
            if (idx < ActiveAnnunciations::MAX_ACTIVE_ANNUNCIATIONS)
            {
                device->mHmiCallback.acknowledgeAlarm(device->mMenuAlarmTypes[idx]);
            }
            device->showAlarmsRecoveryMenu();
        });
        if (item != nullptr)
        {
            lv_obj_set_user_data(item, reinterpret_cast<void *>(static_cast<uintptr_t>(i)));
            if (firstItem == nullptr)
            {
                firstItem = item;
            }
        }
    }
}

void InsuBoxHmiDevice::showPairPhoneScreen()
{
    clearActiveScreen();

    hmi_ui::PairPhoneCallbacks callbacks{};
    callbacks.userData = this;
    callbacks.onBack = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->showSettingsScreen();
        }
    };
    callbacks.onPasskeyAnswer = [](void *userData, bool accept) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->answerPairingRequest(accept);
        }
    };
    mPairPhoneScreen.create(lv_screen_active(), callbacks);
    mHmiCallback.btPairingModeRequest(true);
}

void InsuBoxHmiDevice::leavePairPhoneScreen()
{
    if (mPairPhoneScreen.isCreated())
    {
        mPairPhoneScreen.reset();
        mPairingConn = nullptr;
        mHmiCallback.btPairingModeRequest(false);
    }
}

void InsuBoxHmiDevice::refreshNotifications()
{
    if (mActiveOverlayKind == ActiveOverlayKind::STOP_CONFIRM)
    {
        const PumpActiveMode mode = mState.pump.activeMode;
        const bool activeDelivery = (mode == PumpActiveMode::DELIVERING_BOLUS || mode == PumpActiveMode::PRIMING ||
                                     mode == PumpActiveMode::RETRACTING || mode == PumpActiveMode::CALIBRATING);
        if (!activeDelivery)
        {
            mAlarmOverlay.close();
            mActiveOverlayKind = ActiveOverlayKind::NONE;
        }
    }

    const auto topAlarm = mState.highestUnacknowledgedAlarm();
    if (mActiveOverlayKind == ActiveOverlayKind::ALARM &&
        (!topAlarm.has_value() || !mState.hasAnnunciation(mActiveAlarmType) ||
         mState.isAnnunciationAcknowledged(mActiveAlarmType)))
    {
        mAlarmOverlay.close();
        mActiveOverlayKind = ActiveOverlayKind::NONE;
    }

    if (topAlarm.has_value())
    {
        const bool needShow = !mAlarmOverlay.isOpen() || mActiveOverlayKind != ActiveOverlayKind::ALARM ||
                              topAlarm->priority > mActiveAlarmPriority || topAlarm->type != mActiveAlarmType;
        if (needShow)
        {
            showAlarmOverlay(*topAlarm, mState.unacknowledgedAlarmCount());
        }
        return;
    }

    if (mState.lastCanceledBolus.sequence != mLastHandledCanceledBolusSeq)
    {
        mLastHandledCanceledBolusSeq = mState.lastCanceledBolus.sequence;
        showCanceledBolusOverlay(mState.lastCanceledBolus);
        return;
    }

    if (mState.calibrationOutcomeSequence != mLastHandledCalibrationOutcomeSeq)
    {
        mLastHandledCalibrationOutcomeSeq = mState.calibrationOutcomeSequence;
        showCalibrationResultOverlay(mState.lastCalibrationOutcome);
        return;
    }

    if (mState.rejectionSequence != mLastHandledRejectionSeq)
    {
        mLastHandledRejectionSeq = mState.rejectionSequence;
        showRejectionOverlay(mState.lastRejection);
        return;
    }
    refreshPhoneNotices();
    syncKeylockOverlay();
}

void InsuBoxHmiDevice::refreshPhoneNotices()
{
    const PumpActiveMode mode = mState.pump.activeMode;
    const bool delivering = mode == PumpActiveMode::DELIVERING_BOLUS || mode == PumpActiveMode::PRIMING ||
                            mode == PumpActiveMode::RETRACTING || mode == PumpActiveMode::CALIBRATING;
    const auto &waiting = mState.pump.waitingPhoneZone;
    if (mActiveOverlayKind == ActiveOverlayKind::PHONE_ZONE && (delivering || !(waiting == mAskedPhoneZone)))
    {
        mAlarmOverlay.close();
        mActiveOverlayKind = ActiveOverlayKind::NONE;
    }
    // Not urgent: never cover Stop or another message, nor interrupt the user in a menu. It is shown later.
    if (delivering || !mOnMainScreen || mAlarmOverlay.isOpen())
    {
        return;
    }
    if (mState.pump.phoneZoneChanges != mLastHandledPhoneZoneChange)
    {
        mLastHandledPhoneZoneChange = mState.pump.phoneZoneChanges;
        char zone[32];
        hmi_ui::formatTimeZone(mState.pump.timeZone, zone, sizeof(zone));
        char detail[48];
        snprintf(detail, sizeof(detail), "Now %s, from phone", zone);
        showPhoneNotice("Time changed", detail);
    }
    else if (mState.pump.phoneProfileChanges != mLastHandledPhoneProfileChange)
    {
        mLastHandledPhoneProfileChange = mState.pump.phoneProfileChanges;
        showPhoneNotice("Basal changed", "New profile, from phone");
    }
    else if (waiting.has_value())
    {
        showPhoneZoneOverlay();
    }
}

void InsuBoxHmiDevice::showPhoneZoneOverlay()
{
    if (!mState.pump.waitingPhoneZone.has_value())
    {
        return;
    }
    mAskedPhoneZone = mState.pump.waitingPhoneZone;
    prepareModalTakeover();
    char offset[16];
    hmi_ui::formatUtcOffset(mState.pump.waitingPhoneZone->totalMinutes(), offset, sizeof(offset));
    char detail[32];
    snprintf(detail, sizeof(detail), "Phone is on %s", offset);

    hmi_ui::AlarmOverlayContent content{};
    content.severity = AlarmSeverity::WARNING;
    content.title = "New time zone?";
    content.detail = detail;
    content.buttonText = "Change";
    content.secondaryButtonText = "Keep";
    mActiveOverlayKind = ActiveOverlayKind::PHONE_ZONE;

    hmi_ui::AlarmOverlayCallbacks callbacks{};
    callbacks.userData = this;
    callbacks.onDismiss = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->mActiveOverlayKind = ActiveOverlayKind::NONE;
            device->showPhoneZoneScreen();
        }
    };
    callbacks.onSecondary = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->mActiveOverlayKind = ActiveOverlayKind::NONE;
            device->mHmiCallback.refusePhoneTimeZoneRequest();
        }
    };
    mAlarmOverlay.show(lv_screen_active(), mInputDevice, content, callbacks);
    syncKeylockOverlay();
}

void InsuBoxHmiDevice::showPhoneNotice(const char *title, const char *detail)
{
    prepareModalTakeover();

    hmi_ui::AlarmOverlayContent content{};
    content.severity = AlarmSeverity::WARNING;
    content.title = title;
    content.detail = detail;
    content.buttonText = "OK";
    mActiveOverlayKind = ActiveOverlayKind::PHONE_NOTICE;

    hmi_ui::AlarmOverlayCallbacks callbacks{};
    callbacks.userData = this;
    callbacks.onDismiss = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->mActiveOverlayKind = ActiveOverlayKind::NONE;
            device->refreshNotifications();
        }
    };
    mAlarmOverlay.show(lv_screen_active(), mInputDevice, content, callbacks);
    syncKeylockOverlay();
}

void InsuBoxHmiDevice::prepareModalTakeover()
{
    mHoldConfirmScreen.cancelHold();
    if (mWakeFilter.isAnyKeyHeld())
    {
        mWakeFilter.swallowUntilRelease();
    }
}

void InsuBoxHmiDevice::showAlarmOverlay(const AlarmMetadata &alarm, uint8_t unackCount)
{
    prepareModalTakeover();
    setDisplayPower(true);

    char badgeBuf[12] = {};
    if (unackCount > 1U)
    {
        snprintf(badgeBuf, sizeof(badgeBuf), "1/%u", static_cast<unsigned>(unackCount));
    }

    hmi_ui::AlarmOverlayContent content{};
    content.severity = alarm.severity;
    content.title = alarm.title;
    content.detail = alarm.action;
    content.badge = (unackCount > 1U) ? badgeBuf : nullptr;
    content.buttonText = "Ack";

    mActiveOverlayKind = ActiveOverlayKind::ALARM;
    mActiveAlarmType = alarm.type;
    mActiveAlarmPriority = alarm.priority;

    hmi_ui::AlarmOverlayCallbacks callbacks{};
    callbacks.userData = this;
    callbacks.onDismiss = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            const AnnunciationType ackedType = device->mActiveAlarmType;
            device->mActiveOverlayKind = ActiveOverlayKind::NONE;
            device->mHmiCallback.acknowledgeAlarm(ackedType);
        }
    };

    mAlarmOverlay.show(lv_screen_active(), mInputDevice, content, callbacks);
    syncKeylockOverlay();
    lv_disp_trig_activity(nullptr);
}

void InsuBoxHmiDevice::showCanceledBolusOverlay(const CanceledBolusSummary &summary)
{
    prepareModalTakeover();
    setDisplayPower(true);
    mHmiCallback.playChime(AudioTone::HMI_CONFIRM);

    char detailBuf[40];
    snprintf(detailBuf, sizeof(detailBuf), "Delivered %.2f / %.2f U", static_cast<double>(summary.deliveredUnits),
             static_cast<double>(summary.requestedUnits));

    hmi_ui::AlarmOverlayContent content{};
    content.severity = AlarmSeverity::WARNING;
    content.title = "Bolus Stopped";
    content.detail = detailBuf;
    content.badge = "STOP";
    content.buttonText = "OK";

    mActiveOverlayKind = ActiveOverlayKind::CANCELED_BOLUS;

    hmi_ui::AlarmOverlayCallbacks callbacks{};
    callbacks.userData = this;
    callbacks.onDismiss = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->mActiveOverlayKind = ActiveOverlayKind::NONE;
            device->refreshNotifications();
        }
    };

    mAlarmOverlay.show(lv_screen_active(), mInputDevice, content, callbacks);
    syncKeylockOverlay();
    lv_disp_trig_activity(nullptr);
}

void InsuBoxHmiDevice::showCalibrationResultOverlay(CalibrationOutcome outcome)
{
    prepareModalTakeover();
    setDisplayPower(true);

    hmi_ui::AlarmOverlayContent content{};
    content.severity = AlarmSeverity::WARNING;
    content.buttonText = "OK";
    if (outcome == CalibrationOutcome::PASSED)
    {
        mHmiCallback.playChime(AudioTone::HMI_SUCCESS);
        content.title = "Calibration OK";
        content.detail = "Sensor ready";
    }
    else if (outcome == CalibrationOutcome::PASSED_RETRACT_NEEDED)
    {
        mHmiCallback.playChime(AudioTone::HMI_CONFIRM);
        content.title = "Calibrated";
        content.detail = "Retract before reservoir";
    }
    else if (outcome == CalibrationOutcome::ABORTED)
    {
        mHmiCallback.playChime(AudioTone::HMI_CONFIRM);
        content.title = "Calibration Stopped";
        content.detail = "Pump not calibrated";
    }
    else
    {
        mHmiCallback.playChime(AudioTone::HMI_CONFIRM);
        content.title = "Calibration Failed";
        content.detail = "Check plunger & retry";
    }

    mActiveOverlayKind = ActiveOverlayKind::CALIBRATION_RESULT;

    hmi_ui::AlarmOverlayCallbacks callbacks{};
    callbacks.userData = this;
    callbacks.onDismiss = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->mActiveOverlayKind = ActiveOverlayKind::NONE;
            device->refreshNotifications();
        }
    };

    mAlarmOverlay.show(lv_screen_active(), mInputDevice, content, callbacks);
    syncKeylockOverlay();
    lv_disp_trig_activity(nullptr);
}

void InsuBoxHmiDevice::showRejectionOverlay(const SafetyRejectionEvent &rejection)
{
    prepareModalTakeover();
    setDisplayPower(true);
    mHmiCallback.playChime(AudioTone::HMI_CONFIRM);

    const RejectionMessage msg = hmi_policy::getRejectionMessage(rejection.reason);
    hmi_ui::AlarmOverlayContent content{};
    content.severity = AlarmSeverity::WARNING;
    content.title = msg.title;
    content.detail = msg.detail;
    content.buttonText = "OK";

    mActiveOverlayKind = ActiveOverlayKind::REJECTION;

    hmi_ui::AlarmOverlayCallbacks callbacks{};
    callbacks.userData = this;
    callbacks.onDismiss = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->mActiveOverlayKind = ActiveOverlayKind::NONE;
            device->refreshNotifications();
        }
    };

    mAlarmOverlay.show(lv_screen_active(), mInputDevice, content, callbacks);
    syncKeylockOverlay();
    lv_disp_trig_activity(nullptr);
}

void InsuBoxHmiDevice::showStopConfirmOverlay()
{
    prepareModalTakeover();
    char detailBuf[40];
    if (mState.hasBolusProgress && !mState.bolusProgress.completed && mState.bolusProgress.requestedAmount > 0.0f)
    {
        snprintf(detailBuf, sizeof(detailBuf), "Delivered %.2f / %.2f U",
                 static_cast<double>(mState.bolusProgress.deliveredAmount),
                 static_cast<double>(mState.bolusProgress.requestedAmount));
    }
    else
    {
        snprintf(detailBuf, sizeof(detailBuf), "Cancel active delivery?");
    }

    hmi_ui::AlarmOverlayContent content{};
    content.severity = AlarmSeverity::CRITICAL;
    content.title = "Stop Bolus?";
    content.detail = detailBuf;
    content.buttonText = "Stop";
    content.secondaryButtonText = "Cancel";

    mActiveOverlayKind = ActiveOverlayKind::STOP_CONFIRM;

    hmi_ui::AlarmOverlayCallbacks callbacks{};
    callbacks.userData = this;
    callbacks.onDismiss = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->mActiveOverlayKind = ActiveOverlayKind::NONE;
            device->mHmiCallback.stopBolusRequest();
        }
    };
    callbacks.onSecondary = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->mActiveOverlayKind = ActiveOverlayKind::NONE;
            device->refreshNotifications();
        }
    };

    mAlarmOverlay.show(lv_screen_active(), mInputDevice, content, callbacks);
    syncKeylockOverlay();
    lv_disp_trig_activity(nullptr);
}

void InsuBoxHmiDevice::handleInputRead(lv_indev_t *indev, lv_indev_data_t *data)
{
    if (mOrigInputReadCb == nullptr || data == nullptr)
    {
        return;
    }
    mOrigInputReadCb(indev, data);
    bool shouldWake = false;
    const bool swallowed = mWakeFilter.filter(*data, mDisplayOn, shouldWake);
    if (shouldWake)
    {
        setDisplayPower(true);
    }
    if (!swallowed && mDisplayOn)
    {
        bool justUnlocked = false;
        bool stepChanged = false;
        if (mKeylock.filter(*data, justUnlocked, stepChanged))
        {
            if (justUnlocked)
            {
                mKeylockOverlay.close();
                mWakeFilter.swallowUntilRelease();
                lv_disp_trig_activity(nullptr);
                mHmiCallback.playChime(AudioTone::HMI_KEY_CLICK);
            }
            else if (stepChanged)
            {
                mKeylockOverlay.setStep(mKeylock.step());
                lv_disp_trig_activity(nullptr);
                if (mKeylock.step() > 0U)
                {
                    mHmiCallback.playChime(AudioTone::HMI_KEY_CLICK);
                }
            }
            return;
        }
        if (mHoldConfirmScreen.isHolding() && !mWakeFilter.isEnterHeldContinuously())
        {
            mHoldConfirmScreen.cancelHold();
        }
        lv_group_t *group = lv_indev_get_group(indev);
        hmi_ui::WakeKeyFilter::mapEditDirection(*data, group != nullptr && lv_group_get_editing(group));
    }
}

bool InsuBoxHmiDevice::isDisplayOn() const
{
    return mDisplayOn;
}

bool InsuBoxHmiDevice::isKeylocked() const
{
    return mKeylock.isLocked();
}

void InsuBoxHmiDevice::syncKeylockOverlay()
{
    if (mKeylock.isLocked())
    {
        const auto placement = mAlarmOverlay.isOpen() ? hmi_ui::KeylockOverlay::Placement::RIGHT_COLUMN
                                                      : hmi_ui::KeylockOverlay::Placement::MAIN_BOTTOM;
        mKeylockOverlay.show(lv_screen_active(), mKeylock.step(), placement);
    }
    else
    {
        mKeylockOverlay.close();
    }
}

void InsuBoxHmiDevice::setBacklight(bool on)
{
#if DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(pwm_backlight))
    if (!pwm_is_ready_dt(&sBacklightPwm))
    {
        return;
    }
    const uint32_t pulse = on ? sBacklightPwm.period : 0U;
    (void)pwm_set_dt(&sBacklightPwm, sBacklightPwm.period, pulse);
#else
    ARG_UNUSED(on);
#endif
}

void InsuBoxHmiDevice::setDisplayPower(bool on)
{
    if (on == mDisplayOn)
    {
        return;
    }
    mDisplayOn = on;
    if (on)
    {
        LOG_DBG("Display on");
        pm_device_action_run(mDisplayDevice, PM_DEVICE_ACTION_RESUME);
        display_blanking_off(mDisplayDevice);
        setBacklight(true);
        syncKeylockOverlay();
        lv_disp_trig_activity(nullptr);
    }
    else
    {
        LOG_DBG("Display off");
        setBacklight(false);
        display_blanking_on(mDisplayDevice);
        pm_device_action_run(mDisplayDevice, PM_DEVICE_ACTION_SUSPEND);
        if (mWakeFilter.isAnyKeyHeld())
        {
            mWakeFilter.swallowUntilRelease();
        }
        mKeylock.lock();
        if (!mOnMainScreen)
        {
            showMainScreen();
        }
        else
        {
            syncKeylockOverlay();
        }
    }
}

void InsuBoxHmiDevice::displayUpdateTask()
{
    const uint32_t userTimeoutMs = static_cast<uint32_t>(mState.displayTimeoutSec) * 1000U;
    const uint32_t displayTimeoutMs =
        mKeylock.isLocked() ? std::min(hmi_ui::KeylockState::LOCKED_WAKE_TIMEOUT_MS, userTimeoutMs) : userTimeoutMs;
    if (lv_disp_get_inactive_time(nullptr) >= displayTimeoutMs && mDisplayOn)
    {
        setDisplayPower(false);
    }
    else if (lv_disp_get_inactive_time(nullptr) < displayTimeoutMs && !mDisplayOn)
    {
        setDisplayPower(true);
    }

    uint32_t sleepMs = lv_timer_handler();
    k_work_schedule_for_queue(&mWorkQueue, &mDisplayUpdateTask.work, K_MSEC(sleepMs));
}

/**** Display Splash Screen Initialization ****/
extern const uint8_t logo_flat_displ_map[];
extern const lv_image_dsc_t logo_flat_displ;

int InsuBoxHmiDevice::writeSplashImage(const struct device *display, const lv_image_dsc_t &image)
{
    constexpr uint32_t PALETTE_COLORS = 4U;
    constexpr uint32_t PALETTE_BYTES = PALETTE_COLORS * 4U;
    constexpr uint16_t MAX_SPLASH_WIDTH = 284U;

    if (display == nullptr || !device_is_ready(display))
    {
        return -ENODEV;
    }
    if (image.data == nullptr || image.header.cf != LV_COLOR_FORMAT_I2 || image.header.w == 0U ||
        image.header.w > MAX_SPLASH_WIDTH || image.header.h == 0U)
    {
        return -EINVAL;
    }

    const uint16_t width = static_cast<uint16_t>(image.header.w);
    const uint16_t height = static_cast<uint16_t>(image.header.h);
    const uint32_t stride = image.header.stride;
    if (stride < static_cast<uint32_t>((width + 3U) / 4U) ||
        image.data_size < PALETTE_BYTES + stride * static_cast<uint32_t>(height))
    {
        return -EINVAL;
    }

    struct display_capabilities caps{};
    display_get_capabilities(display, &caps);

    uint16_t palette16[PALETTE_COLORS]{};
    uint32_t palette32[PALETTE_COLORS]{};
    for (uint32_t i = 0U; i < PALETTE_COLORS; ++i)
    {
        const uint8_t b = image.data[i * 4U + 0U];
        const uint8_t g = image.data[i * 4U + 1U];
        const uint8_t r = image.data[i * 4U + 2U];
        const uint8_t a = image.data[i * 4U + 3U];
        const uint16_t rgb565 =
            static_cast<uint16_t>(((static_cast<uint16_t>(r) & 0xF8U) << 8U) |
                                  ((static_cast<uint16_t>(g) & 0xFCU) << 3U) | (static_cast<uint16_t>(b) >> 3U));
        palette16[i] = (caps.current_pixel_format == PIXEL_FORMAT_RGB_565X)
                           ? static_cast<uint16_t>((rgb565 << 8U) | (rgb565 >> 8U))
                           : rgb565;
        palette32[i] = (static_cast<uint32_t>(a) << 24U) | (static_cast<uint32_t>(r) << 16U) |
                       (static_cast<uint32_t>(g) << 8U) | static_cast<uint32_t>(b);
    }

    const bool isRgb565 =
        (caps.current_pixel_format == PIXEL_FORMAT_RGB_565 || caps.current_pixel_format == PIXEL_FORMAT_RGB_565X);
    const bool isArgb8888 = (caps.current_pixel_format == PIXEL_FORMAT_ARGB_8888);
    if (!isRgb565 && !isArgb8888)
    {
        return -ENOTSUP;
    }

    constexpr uint16_t CHUNK_PIXELS = 32U;
    union
    {
        uint16_t rgb565[CHUNK_PIXELS];
        uint32_t argb8888[CHUNK_PIXELS];
    } chunkBuf{};

    const uint8_t *pixelData = image.data + PALETTE_BYTES;
    for (uint16_t y = 0U; y < height; ++y)
    {
        const uint8_t *srcRow = pixelData + static_cast<uint32_t>(y) * stride;
        for (uint16_t xStart = 0U; xStart < width; xStart = static_cast<uint16_t>(xStart + CHUNK_PIXELS))
        {
            const uint16_t remaining = static_cast<uint16_t>(width - xStart);
            const uint16_t chunkW = (remaining < CHUNK_PIXELS) ? remaining : CHUNK_PIXELS;
            for (uint16_t i = 0U; i < chunkW; ++i)
            {
                const uint16_t x = static_cast<uint16_t>(xStart + i);
                const uint8_t shift = static_cast<uint8_t>(6U - ((x & 3U) * 2U));
                const uint8_t idx = static_cast<uint8_t>((srcRow[x >> 2U] >> shift) & 0x03U);
                if (isRgb565)
                {
                    chunkBuf.rgb565[i] = palette16[idx];
                }
                else
                {
                    chunkBuf.argb8888[i] = palette32[idx];
                }
            }
            const struct display_buffer_descriptor desc = {
                .buf_size = static_cast<uint32_t>(chunkW) * (isRgb565 ? 2U : 4U),
                .width = chunkW,
                .height = 1U,
                .pitch = chunkW,
            };
            const int rc = display_write(display, xStart, y, &desc,
                                         isRgb565 ? static_cast<const void *>(chunkBuf.rgb565)
                                                  : static_cast<const void *>(chunkBuf.argb8888));
            if (rc != 0)
            {
                return rc;
            }
        }
    }

    return 0;
}

static int display_splash_init(void)
{
    const struct device *display = DEVICE_DT_GET(DT_CHOSEN(zephyr_display));
    if (!device_is_ready(display))
    {
        return -ENODEV;
    }
    display_blanking_off(display);

    return InsuBoxHmiDevice::writeSplashImage(display, logo_flat_displ);
}
SYS_INIT(display_splash_init, POST_KERNEL, CONFIG_APPLICATION_INIT_PRIORITY);
