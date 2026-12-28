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
#include "ui/MainScreen.h"
#include "ui/PairPhoneScreen.h"
#include "ui/SafetyLimitsScreen.h"
#include "ui/SettingsScreen.h"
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
    hmi_ui::WakeKeyFilter sWakeFilter{};
} // namespace

InsuBoxHmiDevice::InsuBoxHmiDevice(IHmiCallback &hmiCallback, k_work_q &workQueue)
    : mHmiCallback(hmiCallback), mWorkQueue(workQueue), mMainScreen(createMainScreenInstance()),
      mBolusScreen(createBolusScreenInstance()), mHoldConfirmScreen(createHoldConfirmScreenInstance()),
      mAlarmOverlay(createAlarmOverlayInstance()), mTbrScreen(createTbrScreenInstance()),
      mBasalEditorScreen(createBasalEditorScreenInstance()), mSafetyLimitsScreen(createSafetyLimitsScreenInstance()),
      mStatusScreen(createStatusScreenInstance()), mSettingsScreen(createSettingsScreenInstance()),
      mPairPhoneScreen(createPairPhoneScreenInstance()), mTimeScreen(createTimeScreenInstance())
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
    sWakeFilter.reset();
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
    if (pairing.state == BtPairingState::SUCCEEDED)
    {
        mHmiCallback.playChime(AudioTone::HMI_SUCCESS);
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

void InsuBoxHmiDevice::onStateUpdated(const HmiState &state)
{
    mState = state;
    const bool inBolusFlow = mBolusScreen.isCreated() ||
                             (mHoldConfirmScreen.isCreated() && mPendingConfirmKind == PendingConfirmKind::BOLUS);
    if (inBolusFlow && mState.isBolusBlocked())
    {
        showMainScreen();
    }
    else if (mOnMainScreen && mMainScreen.isCreated())
    {
        mMainScreen.update(mState);
    }
    else if (mTbrScreen.isCreated() && mTbrScreen.viewMode() == hmi_ui::TbrScreen::ViewMode::ACTIVE)
    {
        struct timespec currentTime{};
        (void)sys_clock_gettime(SYS_CLOCK_REALTIME, &currentTime);
        mTbrScreen.updateState(mState, currentTime.tv_sec, mAlarmOverlay.isOpen());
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
        if (!mState.hasTherapySnapshot || !mState.pump.safetyLimits.isValid() ||
            !hmi_ui::SafetyLimitsScreen::limitsEqual(mState.pump.safetyLimits, mPendingSafetyLimitsBaseline))
        {
            mHoldConfirmScreen.cancelHold();
            showSafetyLimitsScreen();
        }
    }
    refreshNotifications();
}

void InsuBoxHmiDevice::onBolusProgressUpdate(BolusProgressUpdate &update)
{
    if (update.kind != DeliveryKind::BOLUS || update.requestedAmount <= 0.0f)
    {
        return;
    }

    if (update.completed)
    {
        if ((update.deliveredAmount + 0.005f) >= update.requestedAmount)
        {
            mHmiCallback.playChime(AudioTone::HMI_SUCCESS);
        }
        return;
    }

    lv_disp_trig_activity(nullptr);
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

void InsuBoxHmiDevice::showBolusConfirmScreen()
{
    if (mState.isBolusBlocked())
    {
        showMainScreen();
        return;
    }

    clearActiveScreen();
    mPendingConfirmKind = PendingConfirmKind::BOLUS;

    char titleBuf[32];
    snprintf(titleBuf, sizeof(titleBuf), "Bolus %.2f U", static_cast<double>(mPendingBolusUnits));

    hmi_ui::HoldConfirmConfig config{};
    config.title = titleBuf;
    config.subtitle = "Hold ENTER 1.5s to deliver";
    config.tone = hmi_ui::HoldConfirmTone::NORMAL;

    hmi_ui::HoldConfirmCallbacks callbacks{};
    callbacks.userData = this;
    callbacks.isEnterStillHeld = [](void *) { return sWakeFilter.isEnterHeldContinuously(); };
    callbacks.onConfirmed = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device == nullptr)
        {
            return;
        }
        sWakeFilter.swallowUntilRelease();
        if (device->mInputDevice != nullptr)
        {
            lv_indev_wait_release(device->mInputDevice);
        }
        if (device->mState.isBolusBlocked())
        {
            LOG_WRN("Bolus confirmation rejected due to active lockout/critical alarm");
            device->showMainScreen();
            return;
        }
        struct timespec currentTime{};
        (void)sys_clock_gettime(SYS_CLOCK_REALTIME, &currentTime);
        LOG_INF("Bolus confirmed: %.2f U, time: %lld", static_cast<double>(device->mPendingBolusUnits),
                static_cast<long long>(currentTime.tv_sec));
        device->mHmiCallback.bolusRequest(device->mPendingBolusUnits, currentTime.tv_sec);
        device->showMainScreen();
    };
    callbacks.onCancel = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->showBolusScreen();
        }
    };

    mHoldConfirmScreen.create(lv_screen_active(), config, callbacks);
}

void InsuBoxHmiDevice::showPrimeConfirmScreen()
{
    clearActiveScreen();
    mPendingConfirmKind = PendingConfirmKind::PRIME;

    hmi_ui::HoldConfirmConfig config{};
    config.title = "Prime Pump";
    config.subtitle = "Disconnect infusion set!";
    config.tone = hmi_ui::HoldConfirmTone::WARNING;

    hmi_ui::HoldConfirmCallbacks callbacks{};
    callbacks.userData = this;
    callbacks.isEnterStillHeld = [](void *) { return sWakeFilter.isEnterHeldContinuously(); };
    callbacks.onConfirmed = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            sWakeFilter.swallowUntilRelease();
            if (device->mInputDevice != nullptr)
            {
                lv_indev_wait_release(device->mInputDevice);
            }
            LOG_INF("Prime pump confirmed from HMI");
            device->mHmiCallback.primeRequest();
            device->showMainScreen();
        }
    };
    callbacks.onCancel = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->showReservoirChangeMenu();
        }
    };

    mHoldConfirmScreen.create(lv_screen_active(), config, callbacks);
}

void InsuBoxHmiDevice::showStorageResetConfirmScreen()
{
    clearActiveScreen();
    mPendingConfirmKind = PendingConfirmKind::STORAGE_RESET;

    hmi_ui::HoldConfirmConfig config{};
    config.title = "Reset Storage Fault";
    config.subtitle = "Clears fault lockout & history";
    config.tone = hmi_ui::HoldConfirmTone::DANGER;

    hmi_ui::HoldConfirmCallbacks callbacks{};
    callbacks.userData = this;
    callbacks.isEnterStillHeld = [](void *) { return sWakeFilter.isEnterHeldContinuously(); };
    callbacks.onConfirmed = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            sWakeFilter.swallowUntilRelease();
            if (device->mInputDevice != nullptr)
            {
                lv_indev_wait_release(device->mInputDevice);
            }
            LOG_WRN("Storage fault reset confirmed from HMI");
            device->mHmiCallback.storageFaultResetRequest();
            device->showMainScreen();
        }
    };
    callbacks.onCancel = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->showAlarmsRecoveryMenu();
        }
    };

    mHoldConfirmScreen.create(lv_screen_active(), config, callbacks);
}

void InsuBoxHmiDevice::showOcclusionClearConfirmScreen()
{
    clearActiveScreen();
    mPendingConfirmKind = PendingConfirmKind::OCCLUSION_CLEAR;

    hmi_ui::HoldConfirmConfig config{};
    config.title = "Clear Occlusion";
    config.subtitle = "Disconnect & inspect set!";
    config.tone = hmi_ui::HoldConfirmTone::DANGER;

    hmi_ui::HoldConfirmCallbacks callbacks{};
    callbacks.userData = this;
    callbacks.isEnterStillHeld = [](void *) { return sWakeFilter.isEnterHeldContinuously(); };
    callbacks.onConfirmed = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            sWakeFilter.swallowUntilRelease();
            if (device->mInputDevice != nullptr)
            {
                lv_indev_wait_release(device->mInputDevice);
            }
            LOG_WRN("Occlusion fault clear confirmed from HMI");
            device->mHmiCallback.clearOcclusionFaultRequest();
            device->showMainScreen();
        }
    };
    callbacks.onCancel = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->showAlarmsRecoveryMenu();
        }
    };

    mHoldConfirmScreen.create(lv_screen_active(), config, callbacks);
}

void InsuBoxHmiDevice::showHardwareClearConfirmScreen()
{
    clearActiveScreen();
    mPendingConfirmKind = PendingConfirmKind::HARDWARE_CLEAR;

    hmi_ui::HoldConfirmConfig config{};
    config.title = "Clear Hardware Fault";
    config.subtitle = "Inspect plunger & drive!";
    config.tone = hmi_ui::HoldConfirmTone::DANGER;

    hmi_ui::HoldConfirmCallbacks callbacks{};
    callbacks.userData = this;
    callbacks.isEnterStillHeld = [](void *) { return sWakeFilter.isEnterHeldContinuously(); };
    callbacks.onConfirmed = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            sWakeFilter.swallowUntilRelease();
            if (device->mInputDevice != nullptr)
            {
                lv_indev_wait_release(device->mInputDevice);
            }
            LOG_WRN("Hardware fault clear confirmed from HMI");
            device->mHmiCallback.clearHardwareFaultRequest();
            device->showMainScreen();
        }
    };
    callbacks.onCancel = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->showAlarmsRecoveryMenu();
        }
    };

    mHoldConfirmScreen.create(lv_screen_active(), config, callbacks);
}

lv_obj_t *InsuBoxHmiDevice::createMenuPage(const char *title, lv_event_cb_t backCb)
{
    if (title == nullptr || backCb == nullptr)
    {
        LOG_ERR("Invalid menu page arguments");
        return nullptr;
    }

    clearActiveScreen();

    lv_obj_t *root = lv_obj_create(lv_screen_active());
    lv_obj_set_size(root, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_color(root, hmi_ui::colorBg(), LV_PART_MAIN);
    lv_obj_set_style_border_width(root, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(root, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(root, 2, LV_PART_MAIN);
    lv_obj_set_style_pad_gap(root, 2, LV_PART_MAIN);
    lv_obj_set_flex_flow(root, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollable(root, false);

    lv_obj_t *header = lv_obj_create(root);
    lv_obj_set_size(header, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(header, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(header, 1, LV_PART_MAIN);
    lv_obj_set_style_border_side(header, LV_BORDER_SIDE_BOTTOM, LV_PART_MAIN);
    lv_obj_set_style_border_color(header, hmi_ui::colorDivider(), LV_PART_MAIN);
    lv_obj_set_style_radius(header, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(header, 4, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(header, 2, LV_PART_MAIN);
    lv_obj_set_style_pad_gap(header, 6, LV_PART_MAIN);
    lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(header, false);

    lv_obj_t *backBtn = lv_button_create(header);
    hmi_ui::styleFlatMenuButton(backBtn);
    lv_obj_set_style_pad_hor(backBtn, 6, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(backBtn, 1, LV_PART_MAIN);
    lv_label_set_text(lv_label_create(backBtn), LV_SYMBOL_LEFT);
    lv_obj_add_event_cb(backBtn, backCb, LV_EVENT_CLICKED, this);

    lv_obj_t *titleLabel = lv_label_create(header);
    lv_label_set_text(titleLabel, title);
    lv_obj_set_style_text_color(titleLabel, hmi_ui::colorViolet(), LV_PART_MAIN);

    lv_obj_t *list = lv_obj_create(root);
    lv_obj_set_width(list, lv_pct(100));
    lv_obj_set_flex_grow(list, 1);
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(list, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(list, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_gap(list, 3, LV_PART_MAIN);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);

    lv_group_set_editing(lv_group_get_default(), false);
    return list;
}

lv_obj_t *InsuBoxHmiDevice::addMenuItem(lv_obj_t *list, const char *text, lv_event_cb_t clickCb, bool hasSubmenu,
                                        void *userData)
{
    if (list == nullptr || text == nullptr || clickCb == nullptr)
    {
        LOG_ERR("Invalid menu item arguments");
        return nullptr;
    }

    lv_obj_t *item = lv_button_create(list);
    hmi_ui::styleFlatMenuButton(item);
    lv_obj_set_size(item, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(item, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(item, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_hor(item, 8, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(item, 4, LV_PART_MAIN);
    lv_obj_set_scroll_on_focus(item, true);
    lv_label_set_text(lv_label_create(item), text);
    if (hasSubmenu)
    {
        lv_label_set_text(lv_label_create(item), LV_SYMBOL_RIGHT);
    }
    lv_obj_add_event_cb(item, clickCb, LV_EVENT_CLICKED, (userData != nullptr) ? userData : this);
    return item;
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
        list, "Reservoir change",
        [](lv_event_t *e) {
            auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
            if (device != nullptr)
            {
                device->showReservoirChangeMenu();
            }
        },
        true);

    const bool hasAlerts = (mState.activeAnnunciationCount > 0U) ||
                           (mState.hasPumpState && (mState.pump.clockJumpLatched || mState.pump.faultLockout ||
                                                    !mState.pump.timeZone.isValid()));
    const char *alarmsLabel = hasAlerts ? "Alarms & Recovery (!)" : "Alarms & Recovery";
    lv_obj_t *alarmsItem = addMenuItem(
        list, alarmsLabel,
        [](lv_event_t *e) {
            auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
            if (device != nullptr)
            {
                device->showAlarmsRecoveryMenu();
            }
        },
        true);

    addMenuItem(
        list, "Status / History",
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

    addMenuItem(
        list, "Pair phone",
        [](lv_event_t *e) {
            auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
            if (device != nullptr)
            {
                device->showPairPhoneScreen();
            }
        },
        true);

    if (hasAlerts && alarmsItem != nullptr)
    {
        lv_group_focus_obj(alarmsItem);
    }
    else if (therapyItem != nullptr)
    {
        lv_group_focus_obj(therapyItem);
    }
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
    lv_obj_t *resumeItem = stopped ? addTherapyStateItem(list) : nullptr;

    const bool tbrActive = mState.hasPumpState && mState.pump.activeTbr.active;
    lv_obj_t *tbrItem = addMenuItem(
        list, tbrActive ? "Temp Basal (ACTIVE)" : "Temp Basal (TBR)",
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
                device->showBasalEditorScreen();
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
        true);
}

void InsuBoxHmiDevice::showTherapyConfirmScreen(bool stop)
{
    clearActiveScreen();
    mPendingConfirmKind = PendingConfirmKind::THERAPY;
    mPendingTherapyStop = stop;

    hmi_ui::HoldConfirmConfig config{};
    config.title = stop ? "Stop Therapy" : "Resume Therapy";
    config.subtitle = stop ? "No insulin until you resume" : "Insulin starts again";
    config.tone = stop ? hmi_ui::HoldConfirmTone::DANGER : hmi_ui::HoldConfirmTone::NORMAL;

    hmi_ui::HoldConfirmCallbacks callbacks{};
    callbacks.userData = this;
    callbacks.isEnterStillHeld = [](void *) { return sWakeFilter.isEnterHeldContinuously(); };
    callbacks.onConfirmed = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device == nullptr)
        {
            return;
        }
        sWakeFilter.swallowUntilRelease();
        if (device->mInputDevice != nullptr)
        {
            lv_indev_wait_release(device->mInputDevice);
        }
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
    };
    callbacks.onCancel = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->showTherapyMenu();
        }
    };

    mHoldConfirmScreen.create(lv_screen_active(), config, callbacks);
}

void InsuBoxHmiDevice::showTbrScreen()
{
    clearActiveScreen();

    struct timespec currentTime{};
    (void)sys_clock_gettime(SYS_CLOCK_REALTIME, &currentTime);

    hmi_ui::TbrScreenCallbacks callbacks{};
    callbacks.userData = this;
    callbacks.onStartTbr = [](void *userData, float rateUph, uint16_t durationMinutes) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device == nullptr)
        {
            return;
        }
        struct timespec now{};
        (void)sys_clock_gettime(SYS_CLOCK_REALTIME, &now);
        LOG_INF("Temp basal confirmed: %.2f U/h for %u min", static_cast<double>(rateUph),
                static_cast<unsigned>(durationMinutes));
        device->mHmiCallback.tempBasalRequest(rateUph, durationMinutes, now.tv_sec);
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

    mTbrScreen.create(lv_screen_active(), mState, currentTime.tv_sec, callbacks);
}

void InsuBoxHmiDevice::showBasalEditorScreen()
{
    clearActiveScreen();

    hmi_ui::BasalEditorCallbacks callbacks{};
    callbacks.userData = this;
    callbacks.onSave = [](void *userData, const BasalProfile &profile) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            LOG_INF("Basal schedule save confirmed (%u segments)", static_cast<unsigned>(profile.segmentCount));
            device->mHmiCallback.basalProfileUpdateRequest(profile);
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

    mBasalEditorScreen.create(lv_screen_active(), mState, callbacks);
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
    if (!mState.hasTherapySnapshot || !mState.pump.safetyLimits.isValid())
    {
        showSafetyLimitsScreen();
        return;
    }
    clearActiveScreen();
    mPendingConfirmKind = PendingConfirmKind::SAFETY_LIMITS;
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

    hmi_ui::HoldConfirmCallbacks callbacks{};
    callbacks.userData = this;
    callbacks.isEnterStillHeld = [](void *userData) -> bool {
        (void)userData;
        return sWakeFilter.isEnterHeldContinuously();
    };
    callbacks.onConfirmed = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            sWakeFilter.swallowUntilRelease();
            if (device->mInputDevice != nullptr)
            {
                lv_indev_wait_release(device->mInputDevice);
            }
            LOG_WRN("Raised safety limits confirmed from HMI (profile=%u)",
                    static_cast<unsigned>(device->mPendingSafetyLimits.patientType));
            device->mHmiCallback.safetyLimitsUpdateRequest(device->mPendingSafetyLimits);
            device->showMainScreen();
        }
    };
    callbacks.onCancel = [](void *userData) {
        auto *device = static_cast<InsuBoxHmiDevice *>(userData);
        if (device != nullptr)
        {
            device->showSafetyLimitsScreen();
        }
    };

    mHoldConfirmScreen.create(lv_screen_active(), config, callbacks);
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
    lv_obj_t *list = createMenuPage("Reservoir change", [](lv_event_t *e) {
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

    lv_obj_t *retractItem = addMenuItem(list, "Retract plunger", [](lv_event_t *e) {
        LOG_DBG("Retract plunger requested from HMI");
        auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
        if (device != nullptr)
        {
            device->mHmiCallback.retractRequest();
            device->showMainScreen();
        }
    });

    addMenuItem(
        list, "Prime pump",
        [](lv_event_t *e) {
            auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
            if (device != nullptr)
            {
                device->showPrimeConfirmScreen();
            }
        },
        true);

    if (retractItem != nullptr)
    {
        lv_group_focus_obj(retractItem);
    }
}

void InsuBoxHmiDevice::showAlarmsRecoveryMenu()
{
    lv_obj_t *list = createMenuPage("Alarms & Recovery", [](lv_event_t *e) {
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

    if (mState.hasPumpState && !mState.pump.timeZone.isValid())
    {
        firstItem = addMenuItem(
            list, "Set Time Zone",
            [](lv_event_t *e) {
                auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
                if (device != nullptr)
                {
                    device->showTimeZoneScreen();
                }
            },
            true);
    }

    if (mState.hasPumpState && mState.pump.clockJumpLatched)
    {
        lv_obj_t *item = addMenuItem(list, "Acknowledge Clock Jump", [](lv_event_t *e) {
            auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
            if (device != nullptr)
            {
                device->mHmiCallback.clockJumpAcknowledgeRequest();
                device->showMainScreen();
            }
        });
        if (firstItem == nullptr)
        {
            firstItem = item;
        }
    }

    if (mState.hasPumpState && (mState.pump.faultLockoutMask & FaultLockoutFlags::OCCLUSION) != 0U)
    {
        lv_obj_t *item = addMenuItem(
            list, "Clear Occlusion Fault",
            [](lv_event_t *e) {
                auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
                if (device != nullptr)
                {
                    device->showOcclusionClearConfirmScreen();
                }
            },
            true);
        if (firstItem == nullptr)
        {
            firstItem = item;
        }
    }

    if (mState.hasPumpState && (mState.pump.faultLockoutMask & FaultLockoutFlags::HARDWARE) != 0U)
    {
        lv_obj_t *item = addMenuItem(
            list, "Clear Hardware Fault",
            [](lv_event_t *e) {
                auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
                if (device != nullptr)
                {
                    device->showHardwareClearConfirmScreen();
                }
            },
            true);
        if (firstItem == nullptr)
        {
            firstItem = item;
        }
    }

    const bool storageFaultLatched =
        mState.hasPumpState && ((mState.pump.faultLockoutMask & FaultLockoutFlags::STORAGE) != 0U ||
                                (mState.pump.faultLockout && mState.pump.faultLockoutMask == FaultLockoutFlags::NONE));
    if (storageFaultLatched)
    {
        lv_obj_t *item = addMenuItem(
            list, "Reset Storage Fault",
            [](lv_event_t *e) {
                auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
                if (device != nullptr)
                {
                    device->showStorageResetConfirmScreen();
                }
            },
            true);
        if (firstItem == nullptr)
        {
            firstItem = item;
        }
    }

    for (uint8_t i = 0U; i < mState.activeAnnunciationCount; ++i)
    {
        mMenuAlarmTypes[i] = mState.activeAnnunciations[i];
        const AlarmMetadata meta = hmi_policy::getAlarmMetadata(mMenuAlarmTypes[i]);
        char labelBuf[40];
        snprintf(labelBuf, sizeof(labelBuf), "%s%s", meta.title, mState.annunciationAcknowledged[i] ? " (ack)" : "");

        lv_obj_t *item = addMenuItem(list, labelBuf, [](lv_event_t *e) {
            auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
            auto *btn = static_cast<lv_obj_t *>(lv_event_get_target(e));
            if (device == nullptr || btn == nullptr)
            {
                return;
            }
            const auto idx = reinterpret_cast<uintptr_t>(lv_obj_get_user_data(btn));
            if (idx < HmiState::MAX_ACTIVE_ANNUNCIATIONS)
            {
                const AnnunciationType alarmType = device->mMenuAlarmTypes[idx];
                (void)device->mState.acknowledgeAnnunciation(alarmType);
                device->mHmiCallback.acknowledgeAlarm(alarmType);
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
            device->showMenu();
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
                                     mode == PumpActiveMode::RETRACTING);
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

    if (mState.rejectionSequence != mLastHandledRejectionSeq)
    {
        mLastHandledRejectionSeq = mState.rejectionSequence;
        showRejectionOverlay(mState.lastRejection);
        return;
    }
    refreshTimeZoneNotice();
}

void InsuBoxHmiDevice::refreshTimeZoneNotice()
{
    const PumpActiveMode mode = mState.pump.activeMode;
    const bool delivering = mode == PumpActiveMode::DELIVERING_BOLUS || mode == PumpActiveMode::PRIMING ||
                            mode == PumpActiveMode::RETRACTING;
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
        showPhoneZoneChangedOverlay();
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
}

void InsuBoxHmiDevice::showPhoneZoneChangedOverlay()
{
    prepareModalTakeover();
    char zone[32];
    hmi_ui::formatTimeZone(mState.pump.timeZone, zone, sizeof(zone));
    char detail[48];
    snprintf(detail, sizeof(detail), "Now %s, from phone", zone);

    hmi_ui::AlarmOverlayContent content{};
    content.severity = AlarmSeverity::WARNING;
    content.title = "Time changed";
    content.detail = detail;
    content.buttonText = "OK";
    mActiveOverlayKind = ActiveOverlayKind::PHONE_ZONE_CHANGED;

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
}

void InsuBoxHmiDevice::prepareModalTakeover()
{
    mHoldConfirmScreen.cancelHold();
    if (sWakeFilter.isAnyKeyHeld())
    {
        sWakeFilter.swallowUntilRelease();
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
    const bool swallowed = sWakeFilter.filter(*data, mDisplayOn, shouldWake);
    if (shouldWake)
    {
        setDisplayPower(true);
    }
    if (!swallowed && mDisplayOn)
    {
        if (mHoldConfirmScreen.isHolding() && !sWakeFilter.isEnterHeldContinuously())
        {
            mHoldConfirmScreen.cancelHold();
        }
        lv_group_t *group = lv_indev_get_group(indev);
        hmi_ui::WakeKeyFilter::mapEditDirection(*data, group != nullptr && lv_group_get_editing(group));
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
        lv_disp_trig_activity(nullptr);
    }
    else
    {
        LOG_DBG("Display off");
        setBacklight(false);
        display_blanking_on(mDisplayDevice);
        pm_device_action_run(mDisplayDevice, PM_DEVICE_ACTION_SUSPEND);
        if (!mOnMainScreen)
        {
            showMainScreen();
        }
    }
}

void InsuBoxHmiDevice::displayUpdateTask()
{
    const uint32_t displayTimeoutMs =
        static_cast<uint32_t>((mState.displayTimeoutSec >= 15U) ? mState.displayTimeoutSec
                                                                : CONFIG_IB_HMI_DISPLAY_TIMEOUT_SEC) *
        1000U;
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

hmi_ui::MainScreen &InsuBoxHmiDevice::createMainScreenInstance()
{
    static hmi_ui::MainScreen mainScreen;
    return mainScreen;
}

hmi_ui::BolusScreen &InsuBoxHmiDevice::createBolusScreenInstance()
{
    static hmi_ui::BolusScreen bolusScreen;
    return bolusScreen;
}

hmi_ui::HoldConfirmScreen &InsuBoxHmiDevice::createHoldConfirmScreenInstance()
{
    static hmi_ui::HoldConfirmScreen holdConfirmScreen;
    return holdConfirmScreen;
}

hmi_ui::AlarmOverlay &InsuBoxHmiDevice::createAlarmOverlayInstance()
{
    static hmi_ui::AlarmOverlay alarmOverlay;
    return alarmOverlay;
}

hmi_ui::TbrScreen &InsuBoxHmiDevice::createTbrScreenInstance()
{
    static hmi_ui::TbrScreen tbrScreen;
    return tbrScreen;
}

hmi_ui::BasalEditorScreen &InsuBoxHmiDevice::createBasalEditorScreenInstance()
{
    static hmi_ui::BasalEditorScreen basalEditorScreen;
    return basalEditorScreen;
}

hmi_ui::PairPhoneScreen &InsuBoxHmiDevice::createPairPhoneScreenInstance()
{
    static hmi_ui::PairPhoneScreen pairPhoneScreen;
    return pairPhoneScreen;
}

hmi_ui::SafetyLimitsScreen &InsuBoxHmiDevice::createSafetyLimitsScreenInstance()
{
    static hmi_ui::SafetyLimitsScreen safetyLimitsScreen;
    return safetyLimitsScreen;
}

hmi_ui::StatusScreen &InsuBoxHmiDevice::createStatusScreenInstance()
{
    static hmi_ui::StatusScreen statusScreen;
    return statusScreen;
}

hmi_ui::TimeScreen &InsuBoxHmiDevice::createTimeScreenInstance()
{
    static hmi_ui::TimeScreen timeScreen;
    return timeScreen;
}

hmi_ui::SettingsScreen &InsuBoxHmiDevice::createSettingsScreenInstance()
{
    static hmi_ui::SettingsScreen settingsScreen;
    return settingsScreen;
}

/**** Display Splash Screen Initialization ****/
extern const uint8_t logo_flat_displ_map[];
extern const lv_image_dsc_t logo_flat_displ;

static int display_splash_init(void)
{
    const struct device *display = DEVICE_DT_GET(DT_CHOSEN(zephyr_display));
    if (!device_is_ready(display))
    {
        return -ENODEV;
    }
    display_blanking_off(display);

    const struct display_buffer_descriptor desc = {
        .buf_size = static_cast<uint32_t>(logo_flat_displ.data_size),
        .width = static_cast<uint16_t>(logo_flat_displ.header.w),
        .height = static_cast<uint16_t>(logo_flat_displ.header.h),
        .pitch = static_cast<uint16_t>(logo_flat_displ.header.w),
    };
    display_write(display, 0, 0, &desc, logo_flat_displ_map);

    return 0;
}
SYS_INIT(display_splash_init, POST_KERNEL, CONFIG_APPLICATION_INIT_PRIORITY);
