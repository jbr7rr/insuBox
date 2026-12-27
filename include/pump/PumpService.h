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
#include <utils/mutex.h>
#include <zephyr/kernel.h>

/**
 * @brief Class C pump service coordinating safety gating, basal scheduling, persistence, and actuation.
 */
class PumpService : public IPumpDeviceCallback
{
public:
    /**
     * @brief Construct PumpService with Kconfig-selected device, storage, clock, and workqueue.
     *
     * @param dispatcher Event dispatcher used for inter-service communication.
     */
    explicit PumpService(EventDispatcher &dispatcher);

    /**
     * @brief Construct PumpService with an injected pump device and default storage/clock/workqueue.
     *
     * @param dispatcher Event dispatcher used for inter-service communication.
     * @param pumpDevice Concrete or mock pump device implementation.
     */
    PumpService(EventDispatcher &dispatcher, IPumpDevice &pumpDevice);

    /**
     * @brief Construct PumpService with injected device, storage, and clock on the default workqueue.
     *
     * @param dispatcher Event dispatcher used for inter-service communication.
     * @param pumpDevice Concrete or mock pump device implementation.
     * @param storage Non-volatile storage backend for `DeliveryLedger`.
     * @param clock Wall-clock and monotonic uptime provider.
     */
    PumpService(EventDispatcher &dispatcher, IPumpDevice &pumpDevice, IStorage &storage, IClock &clock);

    /**
     * @brief Construct PumpService with all dependencies explicitly injected.
     *
     * @param dispatcher Event dispatcher used for inter-service communication.
     * @param pumpDevice Concrete or mock pump device implementation.
     * @param storage Non-volatile storage backend for `DeliveryLedger`.
     * @param clock Wall-clock and monotonic uptime provider.
     * @param workQueue Zephyr workqueue used to serialize pump commands and basal ticks.
     */
    PumpService(EventDispatcher &dispatcher, IPumpDevice &pumpDevice, IStorage &storage, IClock &clock,
                struct k_work_q &workQueue);

    /**
     * @brief Destroy the PumpService instance and cancel pending work items.
     */
    ~PumpService();

    /**
     * @brief Initialize ledger, safety supervisor, basal scheduler, pump device, and event subscriptions.
     */
    void init();

    /**
     * @brief Evaluate one periodic basal scheduling tick and trigger a micro-bolus if due.
     */
    void tickBasal();

    /**
     * @brief Block until all queued EventDispatcher commands have been processed on the service workqueue.
     */
    void flushCommands();

    /**
     * @brief Return a reference to the internal `SafetySupervisor`.
     *
     * @return Reference to the `SafetySupervisor` instance.
     */
    SafetySupervisor &getSafetySupervisor()
    {
        return mSafetySupervisor;
    }

    /**
     * @brief Return a reference to the internal `BasalScheduler`.
     *
     * @return Reference to the `BasalScheduler` instance.
     */
    BasalScheduler &getBasalScheduler()
    {
        return mBasalScheduler;
    }

    /**
     * @brief Return a reference to the internal `DeliveryLedger`.
     *
     * @return Reference to the `DeliveryLedger` instance.
     */
    DeliveryLedger &getDeliveryLedger()
    {
        return mLedger;
    }

    /**
     * @brief Return whether `PumpService::init()` encountered a storage/ledger initialization failure.
     *
     * @return True if `DeliveryLedger::init()` failed during startup, false otherwise.
     */
    bool hasInitFailure() const
    {
        return mInitFailed.load();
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
        STORAGE_FAULT_RESET,
        STATE_SNAPSHOT_REQUEST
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
    void enqueueCommand(CommandType type);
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
    PumpTherapySnapshot buildTherapySnapshotLocked() const;
    void publishTherapySnapshot();
    ClockSyncSideEffects syncPumpClockLocked(time_t now);
    void syncStateFromLedgerLocked();
    bool beginDeliveryLocked(DeliveryKind kind, float units, time_t now, uint32_t stopGeneration,
                             bool &canceledBeforeStart, SafetyDecision &decision);
    void logRejectionAlarmLocked(const SafetyDecision &decision, float value, time_t now);
    void dispatchClockSyncEvents(const ClockSyncSideEffects &clockSync, bool dispatchJump);
    void startDeviceBolus(float units, time_t timestamp, uint32_t stopGeneration);
    void emitRejection(const SafetyDecision &decision, float requestedUnits);
    void syncPlungerStateToLedger();

    EventDispatcher &mDispatcher;
    IPumpDevice &mPumpDevice;
    IClock &mClock;
    struct k_work_q &mWorkQueue;
    utils::mutex mMutex;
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
    std::atomic<bool> mInitFailed{false};
    int64_t mLastBasalUptimeSec{-1};

    static IPumpDevice &getPumpDevice(IPumpDeviceCallback &pumpDeviceCallback);
    static IStorage &getDefaultStorage();
    static IClock &getDefaultClock();
    static struct k_work_q &getDefaultWorkQueue();
};

#endif // PUMP_SERVICE_H
