#ifndef VIRTUAL_PUMP_DEVICE_H
#define VIRTUAL_PUMP_DEVICE_H

#ifdef CONFIG_IB_PUMP_VIRTUAL

#include <pump/IPumpDevice.h>
#include <pump/PumpService.h>
#include <zephyr/kernel.h>

/**
 * @brief Simulated insulin pump device used on `native_sim` and virtual builds.
 */
class VirtualPumpDevice : public IPumpDevice
{
public:
    /**
     * @brief Construct the virtual pump device.
     *
     * @param pumpDeviceCallback Callback interface receiving simulated status and progress updates.
     */
    VirtualPumpDevice(IPumpDeviceCallback &pumpDeviceCallback);

    /**
     * @brief Destroy the VirtualPumpDevice instance.
     */
    ~VirtualPumpDevice();

    /**
     * @brief Initialize the virtual pump state and work items.
     */
    void init() override;

    /**
     * @brief Start a simulated bolus delivery.
     *
     * @param amount Insulin amount to deliver in Units.
     * @param timestamp Wall-clock timestamp of the request.
     */
    void onBolusRequest(float amount, time_t timestamp) override;

    /**
     * @brief Cancel any in-progress simulated bolus delivery.
     */
    void onStopBolusRequest() override;

    /**
     * @brief Simulate retracting the plunger and detaching/unpriming the reservoir.
     */
    void onRetractRequest() override;

    /**
     * @brief Simulate priming the reservoir and transitioning the pump to primed state.
     */
    void onPrimeRequest() override;

private:
    struct SubContainer
    {
        VirtualPumpDevice *pumpDevice;
        k_work_delayable statusWork;
        float requestedBolus;
        float deliveredBolus;
        time_t requestedTimestamp;
    };

    SubContainer mSubContainer;
    IPumpDeviceCallback &mPumpDeviceCallback;

    float mReservoirLevel = 300.0f;
    bool mPrimed = false;

    void _updateStatus();
};

#endif // CONFIG_IB_VIRTUAL_PUMP
#endif // VIRTUAL_PUMP_DEVICE_H
