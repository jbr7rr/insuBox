#ifndef INSUBOX_HMI_DEVICE_H
#define INSUBOX_HMI_DEVICE_H

#ifdef CONFIG_IB_HMI_INSUBOX

#include <hmi/IHmiDevice.h>
#include <lvgl.h>
#include <optional>

#include <zephyr/device.h>
#include <zephyr/drivers/display.h>
#include <zephyr/kernel.h>

namespace hmi_ui
{
    class AlarmOverlay;
    struct AlarmOverlayContent;
    class BasalEditorScreen;
    class BolusScreen;
    struct HoldConfirmConfig;
    class HoldConfirmScreen;
    enum class HoldConfirmTone : uint8_t;
    class KeylockOverlay;
    class KeylockState;
    class MainScreen;
    class SafetyLimitsScreen;
    class SettingsScreen;
    class StatusScreen;
    class TbrScreen;
    class TimeScreen;
    class PairPhoneScreen;
    class WakeKeyFilter;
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

    /**
     * @brief Decode and write an indexed LVGL splash image to a Zephyr display device.
     *
     * @param display Target Zephyr display device.
     * @param image LVGL 2-bit indexed (`LV_COLOR_FORMAT_I2`) splash image descriptor.
     * @return 0 on success, or a negative errno value on failure.
     */
    static int writeSplashImage(const struct device *display, const lv_image_dsc_t &image);

protected:
    void init() override;
    void onUserBtPairingRequest(struct bt_conn *conn, uint32_t passkey) override;
    void onBtBluetoothStateChanged(struct bt_conn *conn, BtState state) override;
    void onBtPairingStateChanged(const BtPairingStateChanged &pairing) override;
    void onStateUpdated(const HmiState &state) override;
    void onBasalTemplateView(const BasalTemplateView &view) override;
    void setDisplayPower(bool on);
    bool isDisplayOn() const;
    bool isKeylocked() const;

private:
    enum class ActiveOverlayKind : uint8_t
    {
        NONE = 0U,
        ALARM,
        REJECTION,
        CANCELED_BOLUS,
        CALIBRATION_RESULT,
        STOP_CONFIRM,
        PHONE_ZONE,
        PHONE_NOTICE
    };

    enum class PendingConfirmKind : uint8_t
    {
        NONE = 0U,
        BOLUS,
        PRIME,
        CALIBRATE,
        STORAGE_RESET,
        OCCLUSION_CLEAR,
        HARDWARE_CLEAR,
        MAGNETIC_CLEAR,
        SAFETY_LIMITS,
        THERAPY,
        BASAL_TEMPLATE_RESET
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
    bool mOnBasalProfilesMenu = false;
    bool mOnBasalSlotMenu = false;
    bool mOnBasalActivateConfirm = false;
    bool mTherapyMenuStopped = false; ///< What the open Therapy menu shows.
    bool mMenuHasAlerts = false;
    uint8_t mSelectedBasalTemplate{0U};
    uint8_t mBasalMenuActiveTemplate{0U};
    uint8_t mBasalMenuConfiguredMask{0U};
    uint32_t mBasalMenuRevision{0U};
    uint8_t mPendingBasalEditorTemplate{0U};
    char mPendingBasalResetTitle[24]{};
    lv_obj_t *mMenuList{nullptr};
    HmiState mState{};

    ActiveOverlayKind mActiveOverlayKind{ActiveOverlayKind::NONE};
    PendingConfirmKind mPendingConfirmKind{PendingConfirmKind::NONE};
    AnnunciationType mActiveAlarmType{AnnunciationType::SYSTEM_ISSUE};
    uint8_t mActiveAlarmPriority{0U};
    uint32_t mLastHandledRejectionSeq{0U};
    uint32_t mLastHandledCanceledBolusSeq{0U};
    uint32_t mLastHandledCalibrationOutcomeSeq{0U};
    uint32_t mLastHandledPhoneZoneChange{0U};
    uint32_t mLastHandledPhoneProfileChange{0U};
    std::optional<PhoneTimeZone> mAskedPhoneZone{}; ///< The phone's zone in the open question.
    float mPendingBolusUnits{0.0f};
    bool mPendingTherapyStop{false};
    SafetyLimits mPendingSafetyLimits{};
    SafetyLimits mPendingSafetyLimitsBaseline{};
    std::array<AnnunciationType, ActiveAnnunciations::MAX_ACTIVE_ANNUNCIATIONS> mMenuAlarmTypes{};
    void (*mPendingConfirmAction)(InsuBoxHmiDevice *){nullptr};
    void (*mPendingCancelAction)(InsuBoxHmiDevice *){nullptr};

    struct UiInstances;
    IHmiCallback &mHmiCallback;
    k_work_q &mWorkQueue;
    hmi_ui::WakeKeyFilter &mWakeFilter;
    hmi_ui::KeylockState &mKeylock;
    hmi_ui::KeylockOverlay &mKeylockOverlay;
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
    void openHoldConfirm(PendingConfirmKind kind, const hmi_ui::HoldConfirmConfig &config,
                         void (*onConfirmed)(InsuBoxHmiDevice *), void (*onCancel)(InsuBoxHmiDevice *));
    void openSimpleHoldConfirm(PendingConfirmKind kind, const char *title, const char *subtitle,
                               hmi_ui::HoldConfirmTone tone, void (*onConfirmed)(InsuBoxHmiDevice *),
                               void (*onCancel)(InsuBoxHmiDevice *));
    void showMainScreen();
    void showBolusScreen();
    void showBolusConfirmScreen();
    void showPrimeConfirmScreen();
    void showCalibrateConfirmScreen();
    void showStorageResetConfirmScreen();
    void showOcclusionClearConfirmScreen();
    void showHardwareClearConfirmScreen();
    void showMagneticClearConfirmScreen();
    void showMenu();
    void populateMenuItems(lv_obj_t *list, bool hasAlerts);
    bool hasMenuAlerts() const;
    void showTherapyMenu();
    void showTherapyConfirmScreen(bool stop);
    lv_obj_t *addTherapyStateItem(lv_obj_t *list);
    void showTbrScreen();
    void showBasalProfilesMenu();
    void handleBasalProfileSelected(uint8_t templateNumber);
    void showBasalSlotMenu(uint8_t templateNumber);
    void showBasalTemplateActivateConfirmScreen(uint8_t templateNumber);
    void showBasalTemplateResetConfirmScreen(uint8_t templateNumber);
    void startNewBasalTemplateEditor(uint8_t templateNumber);
    void openBasalEditorScreen(const BasalProfile &profile, uint8_t templateNumber, uint32_t expectedRevision);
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
    void addRecoveryMenuItems(lv_obj_t *list, lv_obj_t *&firstItem);
    void addActiveAlarmMenuItems(lv_obj_t *list, lv_obj_t *&firstItem);
    void showPairPhoneScreen();
    void leavePairPhoneScreen();
    void refreshNotifications();
    void prepareModalTakeover();
    void showNoticeOverlay(ActiveOverlayKind kind, const hmi_ui::AlarmOverlayContent &content, bool wakeDisplay = true);
    void showAlarmOverlay(const AlarmMetadata &alarm, uint8_t unackCount);
    void showCanceledBolusOverlay(const CanceledBolusSummary &summary);
    void showCalibrationResultOverlay(CalibrationOutcome outcome);
    void showRejectionOverlay(const SafetyRejectionEvent &rejection);
    void showStopConfirmOverlay();
    lv_obj_t *createMenuPage(const char *title, lv_event_cb_t backCb);
    lv_obj_t *addMenuItem(lv_obj_t *list, const char *text, lv_event_cb_t clickCb, bool hasSubmenu = false,
                          void *userData = nullptr, bool danger = false);

    void answerPairingRequest(bool accept);
    void dropPairingRequest(const bt_conn *conn);
    void displayUpdateTask();
    void syncKeylockOverlay();
    void setBacklight(bool on);
    void handleInputRead(lv_indev_t *indev, lv_indev_data_t *data);

    static UiInstances &uiInstances();
};

#endif // CONFIG_IB_HMI_INSUBOX
#endif // INSUBOX_HMI_DEVICE_H
