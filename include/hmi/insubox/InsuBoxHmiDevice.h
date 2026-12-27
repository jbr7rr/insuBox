#ifndef INSUBOX_HMI_DEVICE_H
#define INSUBOX_HMI_DEVICE_H

#ifdef CONFIG_IB_HMI_INSUBOX

#include <hmi/HmiService.h>
#include <hmi/IHmiDevice.h>
#include <lvgl.h>

#include <zephyr/device.h>
#include <zephyr/drivers/display.h>

class Buzzer;
namespace hmi_ui
{
    class MainScreen;
}

/**
 * @brief LVGL hardware HMI device implementation for the InsuBox display and keypad.
 */
class InsuBoxHmiDevice : public IHmiDevice
{
public:
    /**
     * @brief Construct the InsuBox hardware HMI device.
     *
     * @param hmiCallback Callback interface for user-initiated HMI actions.
     * @param workQueue Work queue used for display refresh tasks.
     */
    InsuBoxHmiDevice(IHmiCallback &hmiCallback, k_work_q &workQueue);

    /**
     * @brief Destroy the InsuBoxHmiDevice instance.
     */
    ~InsuBoxHmiDevice() override;

protected:
    void init() override;
    void onUserBtPairingRequest(struct bt_conn *conn, uint32_t passkey) override;
    void onBtBluetoothStateChanged(struct bt_conn *conn, BtState state) override;
    void onBolusProgressUpdate(BolusProgressUpdate &update) override;
    void onStateUpdated(const HmiState &state) override;

private:
    struct DisplayUpdateTask
    {
        InsuBoxHmiDevice *device;
        struct k_work_delayable work;
    };
    DisplayUpdateTask mDisplayUpdateTask;

    struct PairingScreenEntry
    {
        InsuBoxHmiDevice *device;
        bt_conn *conn = nullptr;
        lv_obj_t *screen = nullptr;
    };
    PairingScreenEntry mPairingScreens[CONFIG_IB_BT_MAX_CLIENT_CONNECTIONS];
    bool mDisplayOn = true;
    bool mOnMainScreen = false;
    HmiState mState{};

    struct BolusUiState
    {
        lv_obj_t *popup = nullptr;
        lv_group_t *popupGroup = nullptr;
        bool hiddenForCurrentBolus = false;
        BolusProgressUpdate currentUpdate{};
    } mBolusUi;

    IHmiCallback &mHmiCallback;
    k_work_q &mWorkQueue;
    Buzzer &mBuzzer;
    hmi_ui::MainScreen &mMainScreen;

    const struct device *mDisplayDevice;
    const struct device *mKeypadDevice;
    lv_indev_t *mInputDevice = nullptr;
    lv_indev_read_cb_t mOrigInputReadCb = nullptr;

    void showMainScreen();
    void showBolusScreen();
    void showMenu();
    void showReservoirChangeMenu();
    lv_obj_t *createMenuPage(const char *title, lv_event_cb_t backCb);
    lv_obj_t *addMenuItem(lv_obj_t *list, const char *text, lv_event_cb_t clickCb, bool hasSubmenu = false);
    void createBolusProgressPopup();
    void closeBolusProgressPopup();
    void createBolusProgressWidget();

    PairingScreenEntry *storePairingScreen(bt_conn *conn, lv_obj_t *screen);
    void removePairingScreen(bt_conn *conn);
    void displayUpdateTask();
    void setDisplayPower(bool on);
    void setBacklight(bool on);
    void handleInputRead(lv_indev_t *indev, lv_indev_data_t *data);

    static Buzzer &createBuzzerInstance();
    static hmi_ui::MainScreen &createMainScreenInstance();
};

#endif // CONFIG_IB_HMI_INSUBOX
#endif // INSUBOX_HMI_DEVICE_H
