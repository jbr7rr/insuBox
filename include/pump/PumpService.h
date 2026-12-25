#ifndef PUMP_SERVICE_H
#define PUMP_SERVICE_H

#include <events/EventDispatcher.h>
#include <pump/BasalScheduler.h>
#include <pump/DeliveryLedger.h>
#include <pump/IClock.h>
#include <pump/IPumpDevice.h>
#include <pump/IStorage.h>
#include <pump/SafetySupervisor.h>

class PumpService : public IPumpDeviceCallback
{
public:
    explicit PumpService(EventDispatcher &dispatcher);
    PumpService(EventDispatcher &dispatcher, IPumpDevice &pumpDevice);
    PumpService(EventDispatcher &dispatcher, IPumpDevice &pumpDevice, IStorage &storage, IClock &clock);
    ~PumpService();

    void init();
    void tickBasal();

    SafetySupervisor &getSafetySupervisor()
    {
        return mSafetySupervisor;
    }
    BasalScheduler &getBasalScheduler()
    {
        return mBasalScheduler;
    }
    DeliveryLedger &getDeliveryLedger()
    {
        return mLedger;
    }

protected:
    void pumpStatusUpdate(const PumpStatus &status) override;
    void bolusProgressUpdate(const BolusProgressUpdate &update) override;

private:
    void subscribeEvents();
    void handleBolusRequest(const BolusRequest &request);
    void handleStopBolus();
    void handleRetractRequest();
    void handlePrimeRequest();
    void handleTempBasalRequest(const TempBasalRequest &request);
    void handleCancelTempBasal();
    void handleBasalProfileUpdate(const BasalProfileUpdate &update);
    void handleSafetyLimitsUpdate(const SafetyLimitsUpdate &update);
    void handleUsbConnectionStateChanged(const UsbConnectionStateChanged &event);
    void emitRejection(const SafetyDecision &decision, float requestedUnits);
    void syncPlungerStateToLedger();

    EventDispatcher &mDispatcher;
    IPumpDevice &mPumpDevice;
    IClock &mClock;
    DeliveryLedger mLedger;
    SafetySupervisor mSafetySupervisor;
    BasalScheduler mBasalScheduler;

    /**
     * @brief Get the internal pump device object of the selected type in Kconfig
     */
    static IPumpDevice &getPumpDevice(IPumpDeviceCallback &pumpDeviceCallback);
    static IStorage &getDefaultStorage();
    static IClock &getDefaultClock();
};

#endif // PUMP_SERVICE_H
