#ifndef IPUMP_DEVICE_H
#define IPUMP_DEVICE_H

#include <ctime>
#include <pump/PumpServiceMessages.h>

class IPumpDeviceCallback
{
public:
    /**
     * @brief Virtual destructor.
     */
    virtual ~IPumpDeviceCallback() = default;

    /**
     * @brief Callback for pump status updates.
     *
     * @param status The updated pump status.
     */
    virtual void pumpStatusUpdate(const PumpStatus &status) = 0;

    /**
     * @brief Callback for bolus progress updates.
     *
     * @param update The updated bolus progress.
     */
    virtual void bolusProgressUpdate(const BolusProgressUpdate &update) = 0;

    /**
     * @brief Callback for hardware/actuation faults detected by the pump device.
     *
     * @param fault Fault annunciation type (e.g. `OCCLUSION_DETECTED`, `MECHANICAL_ISSUE`).
     */
    virtual void hardwareFaultDetected(AnnunciationType fault)
    {
        (void)fault;
    }
};

class IPumpDevice
{
public:
    /**
     * @brief Virtual destructor.
     */
    virtual ~IPumpDevice() = default;

    /**
     * @brief Initialize the pump device hardware or simulator.
     */
    virtual void init() = 0;

    /**
     * @brief Handle a bolus request.
     * @param amount The amount of insulin to deliver.
     * @param timestamp The timestamp of the request.
     */
    virtual void onBolusRequest(float amount, time_t timestamp) = 0;

    /**
     * @brief Handle a request to stop the bolus delivery.
     */
    virtual void onStopBolusRequest() = 0;

    /**
     * @brief Handle a request to retract the plunger.
     */
    virtual void onRetractRequest() = 0;

    /**
     * @brief Handle a request to prime the pump.
     */
    virtual void onPrimeRequest() = 0;

    /**
     * @brief Play an audible tone on the Class C-owned pump buzzer (or virtual buzzer on `native_sim`).
     *
     * @param tone Semantic tone to play.
     */
    virtual void playAudioTone(AudioTone tone)
    {
        (void)tone;
    }

    /**
     * @brief Stop any currently playing audible tone on the pump buzzer.
     */
    virtual void stopAudioTone() {}
};

#endif // IPUMP_DEVICE_H
