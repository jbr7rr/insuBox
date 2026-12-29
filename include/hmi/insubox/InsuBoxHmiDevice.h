#ifndef INSUBOX_HMI_DEVICE_H
#define INSUBOX_HMI_DEVICE_H

#ifdef CONFIG_IB_HMI_INSUBOX

#include <hmi/HmiService.h>
#include <hmi/IHmiDevice.h>
#include <lvgl.h>
#include <optional>

#include <zephyr/device.h>
#include <zephyr/drivers/display.h>

namespace hmi_ui
{
    class AlarmOverlay;
    class BasalEditorScreen;
    class BolusScreen;
    class HoldConfirmScreen;
    class MainScreen;
    class SafetyLimitsScreen;
    class SettingsScreen;
    class StatusScreen;
    class TbrScreen;
    class TimeScreen;
    class PairPhoneScreen;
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
    void onBtPairingStateChanged(const BtPairingStateChanged &pairing) override;
    void onBolusProgressUpdate(BolusProgressUpdate &update) override;
    void onStateUpdated(const HmiState &state) override;

private:
    enum class ActiveOverlayKind : uint8_t
    {
        NONE = 0U,
        ALARM,
        REJECTION,
        CANCELED_BOLUS,
        STOP_CONFIRM,
        PHONE_ZONE,
        PHONE_NOTICE
    };

    enum class PendingConfirmKind : uint8_t
    {
        NONE = 0U,
        BOLUS,
        PRIME,
        STORAGE_RESET,
        OCCLUSION_CLEAR,
        HARDWARE_CLEAR,
        SAFETY_LIMITS,
        THERAPY
    };

    struct DisplayUpdateTask
    {
        InsuBoxHmiDevice *device;
        struct k_work_delayable work;
    };
    DisplayUpdateTask mDisplayUpdateTask;

    bt_conn *mPairingConn{nullptr}; ///< Phone waiting for the passkey answer.
    bool mDisplayOn = true;
    bool mOnMainScreen = false;
    bool mOnMenuScreen = false;
    bool mOnTherapyMenu = false;
    bool mTherapyMenuStopped = false; ///< What the open Therapy menu shows.
    bool mMenuHasAlerts = false;
    lv_obj_t *mMenuList{nullptr};
    HmiState mState{};

    ActiveOverlayKind mActiveOverlayKind{ActiveOverlayKind::NONE};
    PendingConfirmKind mPendingConfirmKind{PendingConfirmKind::NONE};
    AnnunciationType mActiveAlarmType{AnnunciationType::SYSTEM_ISSUE};
    uint8_t mActiveAlarmPriority{0U};
    uint32_t mLastHandledRejectionSeq{0U};
    uint32_t mLastHandledCanceledBolusSeq{0U};
    uint32_t mLastHandledPhoneZoneChange{0U};
    uint32_t mLastHandledPhoneProfileChange{0U};
    std::optional<PhoneTimeZone> mAskedPhoneZone{}; ///< The phone's zone in the open question.
    float mPendingBolusUnits{0.0f};
    bool mPendingTherapyStop{false};
    SafetyLimits mPendingSafetyLimits{};
    SafetyLimits mPendingSafetyLimitsBaseline{};
    std::array<AnnunciationType, ActiveAnnunciations::MAX_ACTIVE_ANNUNCIATIONS> mMenuAlarmTypes{};

    IHmiCallback &mHmiCallback;
    k_work_q &mWorkQueue;
    hmi_ui::MainScreen &mMainScreen;
    hmi_ui::BolusScreen &mBolusScreen;
    hmi_ui::HoldConfirmScreen &mHoldConfirmScreen;
    hmi_ui::AlarmOverlay &mAlarmOverlay;
    hmi_ui::TbrScreen &mTbrScreen;
    hmi_ui::BasalEditorScreen &mBasalEditorScreen;
    hmi_ui::SafetyLimitsScreen &mSafetyLimitsScreen;
    hmi_ui::StatusScreen &mStatusScreen;
    hmi_ui::SettingsScreen &mSettingsScreen;
    hmi_ui::PairPhoneScreen &mPairPhoneScreen;
    hmi_ui::TimeScreen &mTimeScreen;

    const struct device *mDisplayDevice;
    const struct device *mKeypadDevice;
    lv_indev_t *mInputDevice = nullptr;
    lv_indev_read_cb_t mOrigInputReadCb = nullptr;

    void clearActiveScreen();
    void showMainScreen();
    void showBolusScreen();
    void showBolusConfirmScreen();
    void showPrimeConfirmScreen();
    void showStorageResetConfirmScreen();
    void showOcclusionClearConfirmScreen();
    void showHardwareClearConfirmScreen();
    void showMenu();
    void populateMenuItems(lv_obj_t *list, bool hasAlerts);
    bool hasMenuAlerts() const;
    void showTherapyMenu();
    void showTherapyConfirmScreen(bool stop);
    lv_obj_t *addTherapyStateItem(lv_obj_t *list);
    void showTbrScreen();
    void showBasalEditorScreen();
    void showSafetyLimitsScreen();
    void showSafetyLimitsHoldConfirmScreen(const SafetyLimits &limits);
    void showStatusScreen();
    void showSettingsScreen();
    void showTimeScreen();
    void showTimeZoneScreen();
    void showPhoneZoneScreen();
    void openTimeScreen(uint8_t firstView, void (*onClose)(void *userData));
    bool updateSettingsPages();
    bool isTherapyChoiceOutdated() const;
    void refreshPhoneNotices();
    void showPhoneZoneOverlay();
    void showPhoneNotice(const char *title, const char *detail);
    void showReservoirChangeMenu();
    void showAlarmsRecoveryMenu();
    void showPairPhoneScreen();
    void leavePairPhoneScreen();
    void refreshNotifications();
    void prepareModalTakeover();
    void showAlarmOverlay(const AlarmMetadata &alarm, uint8_t unackCount);
    void showCanceledBolusOverlay(const CanceledBolusSummary &summary);
    void showRejectionOverlay(const SafetyRejectionEvent &rejection);
    void showStopConfirmOverlay();
    lv_obj_t *createMenuPage(const char *title, lv_event_cb_t backCb);
    lv_obj_t *addMenuItem(lv_obj_t *list, const char *text, lv_event_cb_t clickCb, bool hasSubmenu = false,
                          void *userData = nullptr, bool danger = false);

    void answerPairingRequest(bool accept);
    void dropPairingRequest(const bt_conn *conn);
    void displayUpdateTask();
    void setDisplayPower(bool on);
    void setBacklight(bool on);
    void handleInputRead(lv_indev_t *indev, lv_indev_data_t *data);

    static hmi_ui::MainScreen &createMainScreenInstance();
    static hmi_ui::BolusScreen &createBolusScreenInstance();
    static hmi_ui::HoldConfirmScreen &createHoldConfirmScreenInstance();
    static hmi_ui::AlarmOverlay &createAlarmOverlayInstance();
    static hmi_ui::TbrScreen &createTbrScreenInstance();
    static hmi_ui::BasalEditorScreen &createBasalEditorScreenInstance();
    static hmi_ui::PairPhoneScreen &createPairPhoneScreenInstance();
    static hmi_ui::SafetyLimitsScreen &createSafetyLimitsScreenInstance();
    static hmi_ui::StatusScreen &createStatusScreenInstance();
    static hmi_ui::SettingsScreen &createSettingsScreenInstance();
    static hmi_ui::TimeScreen &createTimeScreenInstance();
};

#endif // CONFIG_IB_HMI_INSUBOX
#endif // INSUBOX_HMI_DEVICE_H
