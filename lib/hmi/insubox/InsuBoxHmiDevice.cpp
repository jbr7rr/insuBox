#include <hmi/insubox/InsuBoxHmiDevice.h>

#include <ctime>
#include <lvgl.h>
#include <lvgl_input_device.h>
#include <lvgl_zephyr.h>
#include <string>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/display.h>
#include <zephyr/drivers/pwm.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/pm/device.h>

#include "buzzer/Buzzer.h"
#include "buzzer/Tunes.h"
#include "ui/MainScreen.h"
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
    : mHmiCallback(hmiCallback), mWorkQueue(workQueue), mBuzzer(createBuzzerInstance()),
      mMainScreen(createMainScreenInstance())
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

    mBuzzer.playTune(hmiTuneWelcome);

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
                device->mBuzzer.playTune(hmiTuneKeyClick, 0.6f);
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
    LOG_DBG("passkey=%u", passkey);

    // Define colors
    lv_color_t purple_color = lv_color_hex(0xff00ff);
    lv_color_t black_color = lv_color_hex(0x000000);

    // Create container to organize content - sized to fit the small display (76x284)
    lv_obj_t *cont = lv_obj_create(lv_screen_active());
    PairingScreenEntry *pairingScreenEntry = storePairingScreen(conn, cont);
    if (pairingScreenEntry == nullptr)
    {
        LOG_ERR("Failed to store pairing screen");
        lv_obj_del(cont);
        mHmiCallback.userBtPairingResponse(conn, false);
        return;
    }

    lv_obj_add_event_cb(
        cont,
        [](lv_event_t *e) {
            auto *entry = static_cast<PairingScreenEntry *>(lv_event_get_user_data(e));
            if (entry != nullptr)
            {
                entry->device = nullptr;
                entry->conn = nullptr;
                entry->screen = nullptr;
            }
        },
        LV_EVENT_DELETE, pairingScreenEntry);

    lv_obj_set_size(cont, 260, 70);
    lv_obj_set_style_bg_color(cont, black_color, LV_PART_MAIN);
    lv_obj_set_style_border_width(cont, 3, LV_PART_MAIN);
    lv_obj_set_style_pad_all(cont, 2, LV_PART_MAIN);
    lv_obj_align(cont, LV_ALIGN_CENTER, 0, 0);

    // Show the passkey
    lv_obj_t *passkeyLabel = lv_label_create(cont);
    std::string passkeyText = "Pairing request \nPasskey: " + std::to_string(passkey);
    lv_label_set_text(passkeyLabel, passkeyText.c_str());
    lv_obj_set_style_text_color(passkeyLabel, purple_color, LV_PART_MAIN);
    lv_obj_align(passkeyLabel, LV_ALIGN_LEFT_MID, 10, 0);

    // Create accept button
    lv_obj_t *acceptBtn = lv_btn_create(cont);
    lv_obj_set_size(acceptBtn, 55, 22);
    lv_obj_align(acceptBtn, LV_ALIGN_RIGHT_MID, -10, -15);
    lv_obj_t *acceptLabel = lv_label_create(acceptBtn);
    lv_label_set_text(acceptLabel, "Accept");
    lv_obj_center(acceptLabel);

    // Create reject button
    lv_obj_t *rejectBtn = lv_btn_create(cont);
    lv_obj_set_size(rejectBtn, 55, 22);
    lv_obj_align(rejectBtn, LV_ALIGN_RIGHT_MID, -10, 15);
    lv_obj_t *rejectLabel = lv_label_create(rejectBtn);
    lv_label_set_text(rejectLabel, "Reject");
    lv_obj_center(rejectLabel);

    // Set the callback for the accept button
    lv_obj_add_event_cb(
        acceptBtn,
        [](lv_event_t *e) {
            PairingScreenEntry *entry = static_cast<PairingScreenEntry *>(lv_event_get_user_data(e));
            if (entry != nullptr && entry->device != nullptr)
            {
                InsuBoxHmiDevice *device = entry->device;
                bt_conn *targetConn = entry->conn;
                device->mHmiCallback.userBtPairingResponse(targetConn, true);
                device->removePairingScreen(targetConn);
            }
            else
            {
                LOG_ERR("Failed to get pairing screen entry");
            }
        },
        LV_EVENT_CLICKED, pairingScreenEntry);

    // Set the callback for the reject button
    lv_obj_add_event_cb(
        rejectBtn,
        [](lv_event_t *e) {
            PairingScreenEntry *entry = static_cast<PairingScreenEntry *>(lv_event_get_user_data(e));
            if (entry != nullptr && entry->device != nullptr)
            {
                InsuBoxHmiDevice *device = entry->device;
                bt_conn *targetConn = entry->conn;
                device->mHmiCallback.userBtPairingResponse(targetConn, false);
                device->removePairingScreen(targetConn);
            }
            else
            {
                LOG_ERR("Failed to get pairing screen entry");
            }
        },
        LV_EVENT_CLICKED, pairingScreenEntry);

    lv_group_add_obj(lv_group_get_default(), cont);
    lv_group_focus_obj(acceptBtn);
    lv_disp_trig_activity(nullptr);
    mBuzzer.playTune(hmiTuneKeyRequest, 0.6f);
}

void InsuBoxHmiDevice::onBtBluetoothStateChanged(struct bt_conn *conn, BtState state)
{
    LOG_DBG("state=%d", static_cast<int>(state));
    if (state == BtState::BT_STATE_DISCONNECTED)
    {
        // Remove the pairing screen if it exists
        removePairingScreen(conn);
    }
}

void InsuBoxHmiDevice::onStateUpdated(const HmiState &state)
{
    mState = state;
    if (mOnMainScreen && mMainScreen.isCreated())
    {
        mMainScreen.update(mState);
    }
}

void InsuBoxHmiDevice::onBolusProgressUpdate(BolusProgressUpdate &update)
{
    if (update.kind == DeliveryKind::BASAL || update.requestedAmount <= 0.0f)
    {
        return;
    }

    mBolusUi.currentUpdate = update;

    if (update.completed)
    {
        mBolusUi.hiddenForCurrentBolus = false;
        if (mBolusUi.popup != nullptr)
        {
            // Only play tune when popup is active
            mBuzzer.playTune(hmiTuneSuccess, 0.6f);
            closeBolusProgressPopup();
        }
        return;
    }

    if (mBolusUi.popup == nullptr)
    {
        if (!mBolusUi.hiddenForCurrentBolus)
        {
            createBolusProgressPopup();
        }
        return;
    }

    LOG_DBG("Updating bolus progress popup");
    lv_obj_t *progressBar = lv_obj_get_child(mBolusUi.popup, 0);
    uint32_t progress = static_cast<uint32_t>(update.deliveredAmount * 100.0f / update.requestedAmount);
    lv_bar_set_value(progressBar, progress, LV_ANIM_ON);

    char progressText[50];
    snprintf(progressText, sizeof(progressText), "%.2fU / %.2fU", static_cast<double>(update.deliveredAmount),
             static_cast<double>(update.requestedAmount));
    LOG_DBG("Bolus progress: %s", progressText);
    lv_label_set_text(lv_obj_get_child(mBolusUi.popup, 1), progressText);
    lv_disp_trig_activity(nullptr);
}

void InsuBoxHmiDevice::showMainScreen()
{
    closeBolusProgressPopup();
    mMainScreen.reset();
    lv_obj_clean(lv_screen_active());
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
        if (device != nullptr)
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
    closeBolusProgressPopup();
    mMainScreen.reset();
    mOnMainScreen = false;
    lv_obj_clean(lv_screen_active());

    constexpr int32_t MAX_BOLUS = 30000; // 15.00 units

    // Create the spinbox
    lv_obj_t *spinbox = lv_spinbox_create(lv_screen_active());
    lv_spinbox_set_range(spinbox, 0, MAX_BOLUS);
    lv_spinbox_set_rollover(spinbox, true);
    lv_spinbox_set_digit_format(spinbox, 4, 2);
    lv_spinbox_set_cursor_pos(spinbox, 2);
    lv_obj_set_width(spinbox, 55);
    lv_obj_align(spinbox, LV_ALIGN_CENTER, -32, 0);
    lv_obj_set_style_text_color(spinbox, lv_color_hex(0xff00ff), LV_PART_MAIN);

    // OK button
    lv_obj_t *okBtn = lv_btn_create(lv_screen_active());
    lv_obj_set_size(okBtn, 55, 22);
    lv_obj_align(okBtn, LV_ALIGN_RIGHT_MID, -10, -15);
    lv_obj_t *okLabel = lv_label_create(okBtn);
    lv_label_set_text(okLabel, "OK");
    lv_obj_center(okLabel);

    // Cancel button
    lv_obj_t *cancelBtn = lv_btn_create(lv_screen_active());
    lv_obj_set_size(cancelBtn, 55, 22);
    lv_obj_align(cancelBtn, LV_ALIGN_RIGHT_MID, -10, 15);
    lv_obj_t *cancelLabel = lv_label_create(cancelBtn);
    lv_label_set_text(cancelLabel, "Cancel");
    lv_obj_center(cancelLabel);

    struct BolusSpinboxData
    {
        InsuBoxHmiDevice *device;
        lv_obj_t *spinbox;
    };

    static BolusSpinboxData cbData{this, spinbox};

    lv_obj_add_event_cb(
        cancelBtn,
        [](lv_event_t *e) {
            auto *data = static_cast<BolusSpinboxData *>(lv_event_get_user_data(e));
            data->device->showMainScreen();
        },
        LV_EVENT_CLICKED, &cbData);

    lv_obj_add_event_cb(
        okBtn,
        [](lv_event_t *e) {
            auto *data = static_cast<BolusSpinboxData *>(lv_event_get_user_data(e));
            int32_t value = lv_spinbox_get_value(data->spinbox);
            float bolus = value / 100.0f;
            struct timespec currentTime;
            clock_gettime(CLOCK_REALTIME, &currentTime);
            LOG_INF("Bolus requested: %.2f, time: %lld", static_cast<double>(bolus), currentTime.tv_sec);
            data->device->mHmiCallback.bolusRequest(bolus, currentTime.tv_sec);
            data->device->showMainScreen();
        },
        LV_EVENT_CLICKED, &cbData);

    lv_group_focus_obj(spinbox);
    lv_group_set_editing(lv_group_get_default(), true);
}

lv_obj_t *InsuBoxHmiDevice::createMenuPage(const char *title, lv_event_cb_t backCb)
{
    if (title == nullptr || backCb == nullptr)
    {
        LOG_ERR("Invalid menu page arguments");
        return nullptr;
    }

    closeBolusProgressPopup();
    mMainScreen.reset();
    mOnMainScreen = false;
    lv_obj_clean(lv_screen_active());

    lv_obj_t *root = lv_obj_create(lv_screen_active());
    lv_obj_set_size(root, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_color(root, lv_color_hex(0x000000), LV_PART_MAIN);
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
    lv_obj_set_style_border_color(header, lv_palette_darken(LV_PALETTE_GREY, 3), LV_PART_MAIN);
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
    lv_obj_set_style_text_color(titleLabel, lv_color_hex(0xff00ff), LV_PART_MAIN);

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

lv_obj_t *InsuBoxHmiDevice::addMenuItem(lv_obj_t *list, const char *text, lv_event_cb_t clickCb, bool hasSubmenu)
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
    lv_obj_add_event_cb(item, clickCb, LV_EVENT_CLICKED, this);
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

    lv_obj_t *resChangeItem = addMenuItem(
        list, "Reservoir change",
        [](lv_event_t *e) {
            auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
            if (device != nullptr)
            {
                device->showReservoirChangeMenu();
            }
        },
        true);
    if (resChangeItem != nullptr)
    {
        lv_group_focus_obj(resChangeItem);
    }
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

    addMenuItem(list, "Prime pump", [](lv_event_t *e) {
        LOG_DBG("Prime pump requested from HMI");
        auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
        if (device != nullptr)
        {
            device->mHmiCallback.primeRequest();
            device->showMainScreen();
        }
    });

    addMenuItem(list, "Calibrate plunger", [](lv_event_t *e) {
        LOG_DBG("Calibrate plunger requested from HMI");
        auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
        // TODO
        if (device != nullptr)
        {
            device->showMainScreen();
        }
    });

    if (retractItem != nullptr)
    {
        lv_group_focus_obj(retractItem);
    }
}

void InsuBoxHmiDevice::createBolusProgressPopup()
{
    lv_obj_t *cont = lv_obj_create(lv_screen_active());
    mBolusUi.popup = cont;

    // setup container style
    lv_obj_set_size(cont, 260, 70);
    lv_obj_set_style_bg_color(cont, lv_color_hex(0x000000), LV_PART_MAIN);
    lv_obj_set_style_border_width(cont, 3, LV_PART_MAIN);
    lv_obj_set_style_pad_all(cont, 2, LV_PART_MAIN);
    lv_obj_align(cont, LV_ALIGN_CENTER, 0, 0);

    // Show progress bar
    lv_obj_t *progressBar = lv_bar_create(cont);
    lv_obj_set_size(progressBar, 170, 18);
    lv_obj_align(progressBar, LV_ALIGN_CENTER, -35, -10);
    uint32_t progress =
        static_cast<uint32_t>(mBolusUi.currentUpdate.deliveredAmount * 100.0f / mBolusUi.currentUpdate.requestedAmount);
    lv_bar_set_value(progressBar, progress, LV_ANIM_ON);

    // Label for progress
    lv_obj_t *progressLabel = lv_label_create(cont);
    char progressText[50];
    snprintf(progressText, sizeof(progressText), "%.2fU / %.2fU",
             static_cast<double>(mBolusUi.currentUpdate.deliveredAmount),
             static_cast<double>(mBolusUi.currentUpdate.requestedAmount));
    LOG_DBG("Bolus progress: %s", progressText);
    lv_label_set_text(progressLabel, progressText);
    lv_obj_align(progressLabel, LV_ALIGN_CENTER, -35, 10);

    // Hide button
    lv_obj_t *hideBtn = lv_btn_create(cont);
    lv_obj_set_size(hideBtn, 55, 22);
    lv_obj_align(hideBtn, LV_ALIGN_RIGHT_MID, -10, -15);
    lv_obj_t *hideLabel = lv_label_create(hideBtn);
    lv_label_set_text(hideLabel, "Hide");
    lv_obj_center(hideLabel);

    // Stop button
    lv_obj_t *stopBtn = lv_btn_create(cont);
    lv_obj_set_size(stopBtn, 55, 22);
    lv_obj_align(stopBtn, LV_ALIGN_RIGHT_MID, -10, 15);
    lv_obj_t *stopLabel = lv_label_create(stopBtn);
    lv_label_set_text(stopLabel, "Stop");
    lv_obj_center(stopLabel);

    lv_obj_add_event_cb(
        stopBtn,
        [](lv_event_t *e) {
            auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
            device->mHmiCallback.stopBolusRequest();
            // Do not remove the widget yet, wait for the progress update
        },
        LV_EVENT_CLICKED, this);

    lv_obj_add_event_cb(
        hideBtn,
        [](lv_event_t *e) {
            auto *device = static_cast<InsuBoxHmiDevice *>(lv_event_get_user_data(e));
            if (device != nullptr)
            {
                device->mBolusUi.hiddenForCurrentBolus = true;
                device->closeBolusProgressPopup();
            }
        },
        LV_EVENT_CLICKED, this);

    mBolusUi.popupGroup = lv_group_create();
    if (mBolusUi.popupGroup != nullptr && mInputDevice != nullptr)
    {
        lv_group_add_obj(mBolusUi.popupGroup, hideBtn);
        lv_group_add_obj(mBolusUi.popupGroup, stopBtn);
        lv_indev_set_group(mInputDevice, mBolusUi.popupGroup);
        // Keep one-click Stop available when the popup takes focus from the home screen.
        lv_group_focus_obj(stopBtn);
    }

    lv_disp_trig_activity(nullptr);
}

void InsuBoxHmiDevice::closeBolusProgressPopup()
{
    if (mBolusUi.popupGroup != nullptr)
    {
        if (mInputDevice != nullptr)
        {
            lv_indev_set_group(mInputDevice, lv_group_get_default());
        }
        lv_group_delete(mBolusUi.popupGroup);
        mBolusUi.popupGroup = nullptr;
    }

    if (mBolusUi.popup != nullptr)
    {
        lv_obj_del(mBolusUi.popup);
        mBolusUi.popup = nullptr;
    }
}

InsuBoxHmiDevice::PairingScreenEntry *InsuBoxHmiDevice::storePairingScreen(bt_conn *conn, lv_obj_t *screen)
{
    for (auto &entry : mPairingScreens)
    {
        if (entry.conn == nullptr)
        {
            entry.device = this;
            entry.conn = conn;
            entry.screen = screen;
            return &entry;
        }
    }
    LOG_WRN("Max pairing screens reached, cannot store new screen");
    return nullptr;
}

void InsuBoxHmiDevice::removePairingScreen(bt_conn *conn)
{
    for (auto &entry : mPairingScreens)
    {
        if (entry.conn == conn)
        {
            lv_obj_t *screen = entry.screen;
            entry.device = nullptr;
            entry.conn = nullptr;
            entry.screen = nullptr;
            if (screen != nullptr)
            {
                lv_obj_del(screen);
            }
            return;
        }
    }
}

void InsuBoxHmiDevice::handleInputRead(lv_indev_t *indev, lv_indev_data_t *data)
{
    if (mOrigInputReadCb == nullptr || data == nullptr)
    {
        return;
    }
    mOrigInputReadCb(indev, data);
    bool shouldWake = false;
    (void)sWakeFilter.filter(*data, mDisplayOn, shouldWake);
    if (shouldWake)
    {
        setDisplayPower(true);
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
    constexpr uint32_t DISPLAY_TIMEOUT = CONFIG_IB_HMI_DISPLAY_TIMEOUT_SEC * 1000;
    if (lv_disp_get_inactive_time(nullptr) >= DISPLAY_TIMEOUT && mDisplayOn)
    {
        setDisplayPower(false);
    }
    else if (lv_disp_get_inactive_time(nullptr) < DISPLAY_TIMEOUT && !mDisplayOn)
    {
        setDisplayPower(true);
    }

    uint32_t sleepMs = lv_timer_handler();
    k_work_schedule_for_queue(&mWorkQueue, &mDisplayUpdateTask.work, K_MSEC(sleepMs));
}

Buzzer &InsuBoxHmiDevice::createBuzzerInstance()
{
    static Buzzer buzzer;
    return buzzer;
}

hmi_ui::MainScreen &InsuBoxHmiDevice::createMainScreenInstance()
{
    static hmi_ui::MainScreen mainScreen;
    return mainScreen;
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
