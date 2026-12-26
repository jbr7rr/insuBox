#ifndef PUMP_SERVICE_H
#define PUMP_SERVICE_H

#include <atomic>
#include <cstdint>
#include <events/EventDispatcher.h>
#include <pump/BasalScheduler.h>
#include <pump/DeliveryLedger.h>
#include <pump/IPumpDevice.h>
#include <pump/IStorage.h>
#include <pump/SafetySupervisor.h>
#include <utils/IClock.h>
#include <zephyr/kernel.h>

class PumpService : public IPumpDeviceCallback
{
public:
    explicit PumpService(EventDispatcher &dispatcher);
    PumpService(EventDispatcher &dispatcher, IPumpDevice &pumpDevice);
    PumpService(EventDispatcher &dispatcher, IPumpDevice &pumpDevice, IStorage &storage, IClock &clock);
    PumpService(EventDispatcher &dispatcher, IPumpDevice &pumpDevice, IStorage &storage, IClock &clock,
                struct k_work_q &workQueue);
    ~PumpService();

    void init();
    void tickBasal();

    /**
     * @brief Block until all queued EventDispatcher commands have been processed on the service workqueue.
     */
    void flushCommands();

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
    static constexpr size_t COMMAND_QUEUE_DEPTH = 8U;

    void pumpStatusUpdate(const PumpStatus &status) override;
    void bolusProgressUpdate(const BolusProgressUpdate &update) override;

private:
    static constexpr int32_t BASAL_TICK_INTERVAL_SEC = 60;
    enum class CommandType : uint8_t
    {
        BOLUS_REQUEST = 0U,
        RETRACT_REQUEST,
        PRIME_REQUEST,
        TEMP_BASAL_REQUEST,
        CANCEL_TEMP_BASAL,
        BASAL_PROFILE_UPDATE,
        SAFETY_LIMITS_UPDATE,
        CLOCK_JUMP_ACK,
        STORAGE_FAULT_RESET
    };

    struct ServiceCommand
    {
        CommandType type{CommandType::BOLUS_REQUEST};
        uint32_t stopGeneration{0U};
        union
        {
            BolusRequest bolus;
            TempBasalRequest tempBasal;
            BasalProfileUpdate basalProfile;
            SafetyLimitsUpdate safetyLimits;
        } payload{};
    };

    struct CommandWorkContainer
    {
        struct k_work work;
        PumpService *service;
    };

    struct BasalWorkContainer
    {
        struct k_work_delayable work;
        PumpService *service;
    };

    void subscribeEvents();
    void enqueueCommand(const ServiceCommand &cmd);
    void processQueuedCommands();
    void dispatchCommand(const ServiceCommand &cmd);

    struct ClockSyncSideEffects
    {
        bool jumpLatched{false};
        bool tbrCanceled{false};
    };

    void handleBolusRequest(const BolusRequest &request, uint32_t stopGeneration);
    void handleStopBolus();
    void handleRetractRequest();
    void handlePrimeRequest(uint32_t stopGeneration);
    void handleTempBasalRequest(const TempBasalRequest &request);
    void handleCancelTempBasal();
    void handleBasalProfileUpdate(const BasalProfileUpdate &update);
    void handleSafetyLimitsUpdate(const SafetyLimitsUpdate &update);
    void handleUsbStateSync();
    void handleClockJumpAcknowledge();
    void handleStorageFaultReset();
    ClockSyncSideEffects syncPumpClockLocked(time_t now);
    void emitRejection(const SafetyDecision &decision, float requestedUnits);
    void syncPlungerStateToLedger();

    EventDispatcher &mDispatcher;
    IPumpDevice &mPumpDevice;
    IClock &mClock;
    struct k_work_q &mWorkQueue;
    struct k_mutex mMutex{};
    DeliveryLedger mLedger;
    SafetySupervisor mSafetySupervisor;
    BasalScheduler mBasalScheduler;
    CommandWorkContainer mCommandWork{};
    CommandWorkContainer mUsbWork{};
    BasalWorkContainer mBasalWork{};
    struct k_msgq mCommandQueue{};
    alignas(4) uint8_t mCommandQueueBuf[COMMAND_QUEUE_DEPTH * sizeof(ServiceCommand)]{};
    std::atomic<uint32_t> mStopGeneration{0U};
    std::atomic<bool> mUsbConnected{false};
    int64_t mLastBasalUptimeSec{-1};

    static IPumpDevice &getPumpDevice(IPumpDeviceCallback &pumpDeviceCallback);
    static IStorage &getDefaultStorage();
    static IClock &getDefaultClock();
    static struct k_work_q &getDefaultWorkQueue();
};

#endif // PUMP_SERVICE_H
