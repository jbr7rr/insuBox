#ifndef IPUMP_DEVICE_H
#define IPUMP_DEVICE_H

#include <ctime>
#include <optional>
#include <pump/PumpServiceMessages.h>
#include <utils/sfloat.h>

/**
 * @brief Result of a live Hall-sensor stray magnetic field and plunger-agreement check.
 */
enum class MagneticCheckResult : uint8_t
{
    OK = 0U,           ///< No stray field detected and motor/sensor positions agree within tolerance.
    ANOMALY,           ///< Stray magnetic field or sensor saturation detected.
    POSITION_MISMATCH, ///< No stray field, but motor and sensor positions disagree beyond tolerance.
    UNAVAILABLE        ///< Device is busy, uncalibrated, or motor position is unknown; no valid comparison.
};

/**
 * @brief Partial hardware status reported by an `IPumpDevice` to `PumpService`.
 */
struct PumpStatus
{
    std::optional<TherapyControlState> therapyControlState;
    std::optional<OperationalState> operationalState;
    std::optional<SFloat> reservoirLevel;
    std::optional<bool> reservoirAttached;
    std::optional<bool> primed;
    std::optional<bool> retractCompleted;
    std::optional<bool> retracted; ///< True after a good retract until the plunger moves again.
    std::optional<bool> calibrated;
    std::optional<bool> magneticAnomaly;
};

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

    /**
     * @brief Callback for calibration sweep progress.
     *
     * @param percent Sweep progress, `0..100`.
     */
    virtual void calibrationProgress(uint8_t percent)
    {
        (void)percent;
    }

    /**
     * @brief Callback sent once when a calibration request ends, after its closing status update.
     *
     * @param result Outcome of the calibration.
     */
    virtual void calibrationFinished(CalibrationResult result)
    {
        (void)result;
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
     * @brief Handle a bolus or basal delivery request
     *
     * @param amount Amount of insulin to deliver
     * @param timestamp Timestamp of the request
     * @param deliveryId ID that `onCancelDelivery()` can use to stop this delivery
     */
    virtual void onBolusRequest(float amount, time_t timestamp, uint32_t deliveryId) = 0;

    /**
     * @brief Stop one delivery. Must do nothing if another delivery is running.
     *
     * @param deliveryId ID given to `onBolusRequest()`
     */
    virtual void onCancelDelivery(uint32_t deliveryId) = 0;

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
     * @brief Handle a request to run a full Hall sensor calibration sweep from the retracted position.
     *
     * The device must refuse it with `CalibrationResult::NOT_READY` if the plunger is not retracted.
     * It must always end with one `calibrationFinished()`. If the device was idle, a `pumpStatusUpdate()` comes first.
     */
    virtual void onCalibrateRequest() = 0;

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

    /**
     * @brief Perform a live stray magnetic field and plunger-agreement check while idle.
     *
     * @return `MagneticCheckResult::OK` when clean (or unsupported by a virtual device), `ANOMALY` on stray field,
     *         `POSITION_MISMATCH` if the plunger position disagrees with the motor position, or `UNAVAILABLE` if a
     *         valid comparison cannot be made.
     */
    virtual MagneticCheckResult checkMagneticField()
    {
        return MagneticCheckResult::OK;
    }

    /**
     * @brief Read a live, anomaly-free reservoir level from the Hall position sensor while idle.
     *
     * Used to retry deferred reboot reconciliation once a boot-time magnetic anomaly clears.
     *
     * @return Remaining reservoir volume in insulin Units, or `std::nullopt` if unavailable or anomalous.
     */
    virtual std::optional<float> readTrustedReservoirLevel()
    {
        return std::nullopt;
    }
};

#endif // IPUMP_DEVICE_H
