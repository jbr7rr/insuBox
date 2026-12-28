#ifndef IDS_READ_MODEL_H
#define IDS_READ_MODEL_H

#include <array>
#include <control/IdsEnums.h>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <optional>
#include <pump/ActiveAnnunciations.h>
#include <pump/PumpServiceMessages.h>

/**
 * @brief An encoded characteristic value. Every IDS value fits in the default MTU.
 */
struct IdsPacket
{
    static constexpr size_t MAX_LENGTH = 20U;

    std::array<uint8_t, MAX_LENGTH> data{};
    size_t length{0U};

    /**
     * @brief Append one byte. Ignored when the packet is full.
     *
     * @param value Byte to append.
     */
    void add8(uint8_t value);

    /**
     * @brief Append a 16-bit value, least significant byte first. Ignored when it does not fit.
     *
     * @param value Value to append.
     */
    void add16(uint16_t value);

    /**
     * @brief Append a 32-bit value, least significant byte first. Ignored when it does not fit.
     *
     * @param value Value to append.
     */
    void add32(uint32_t value);

    /**
     * @brief Compare length and contents.
     *
     * @param other Packet to compare with.
     * @return True if both hold the same bytes.
     */
    bool operator==(const IdsPacket &other) const;
};

/**
 * @brief What a phone can read over IDS, built from pump events. No Bluetooth calls and no locking.
 */
class IdsReadModel
{
public:
    /// Characteristics whose value changed, as a bit mask.
    static constexpr uint8_t STATUS = BIT(0);
    static constexpr uint8_t STATUS_CHANGED = BIT(1);
    static constexpr uint8_t ANNUNCIATION = BIT(2);

    /**
     * @brief Take over the state reported by the pump device.
     *
     * @param status Pump status; absent fields keep their value.
     * @return Mask of the characteristics that changed.
     */
    uint8_t onPumpStatus(const PumpStatus &status);

    /**
     * @brief Take over the therapy state, including anything that blocks delivery.
     *
     * @param snapshot Therapy snapshot.
     * @return Mask of the characteristics that changed.
     */
    uint8_t onTherapySnapshot(const PumpTherapySnapshot &snapshot);

    /**
     * @brief Record or clear an annunciation.
     *
     * @param type Annunciation type.
     * @param cancel True when its cause is gone.
     * @return Mask of the characteristics that changed.
     */
    uint8_t onAnnunciation(AnnunciationType type, bool cancel);

    /**
     * @brief Mark an annunciation as acknowledged, on the pump or by a phone.
     *
     * @param type Annunciation type.
     * @return Mask of the characteristics that changed.
     */
    uint8_t onAcknowledge(AnnunciationType type);

    /**
     * @brief Mark an annunciation as snoozed for `annunciation_policy::SNOOZE_SEC`.
     *
     * @param type Annunciation type. Ignored if it is not active or already acknowledged.
     * @param uptimeSec Uptime in seconds.
     * @return Mask of the characteristics that changed.
     */
    uint8_t onSnooze(AnnunciationType type, int64_t uptimeSec);

    /**
     * @brief Make annunciations pending again whose snooze time is over.
     *
     * @param uptimeSec Uptime in seconds.
     * @return Mask of the characteristics that changed.
     */
    uint8_t endSnoozes(int64_t uptimeSec);

    /**
     * @brief Get when `endSnoozes()` has to run next.
     *
     * @return Uptime in seconds, or `std::nullopt` if nothing is snoozed.
     */
    std::optional<int64_t> nextSnoozeEnd() const;

    /**
     * @brief Find an annunciation that is not acknowledged yet.
     *
     * @param instanceId Instance ID that the phone received.
     * @return Annunciation type, or `std::nullopt` if there is none.
     */
    std::optional<AnnunciationType> findAnnunciation(uint16_t instanceId) const;

    /**
     * @brief Take over how much of a bolus was delivered.
     *
     * @param update Progress of a bolus or basal dose.
     */
    void onBolusProgress(const BolusProgressUpdate &update);

    /**
     * @brief Note that the phone's bolus is on its way to the pump. Totals and IDs may be too low from now on.
     *
     * @param requestNumber Number of the request.
     */
    void expectBolus(uint16_t requestNumber);

    /**
     * @brief Take over the pump's answer to a bolus, also when the phone that sent it is gone.
     *
     * @param answer Answer from the pump, possibly to another request.
     */
    void onBolusAnswer(const RequestAnswer &answer);

    /**
     * @brief Check whether a bolus from the phone may have started without being in the last snapshot.
     *
     * @return True until the pump refused it or reported it in a snapshot.
     */
    bool isBolusUnaccounted() const
    {
        return mPhoneBolus.isUnaccounted;
    }

    /**
     * @brief Get the last therapy snapshot. Nothing is ready to deliver before the first one.
     *
     * @return Therapy snapshot.
     */
    const PumpTherapySnapshot &pump() const
    {
        return mAnnunciations.pump;
    }

    /**
     * @brief Set the instance ID of the first annunciation since boot, so IDs are not reused after a restart.
     *
     * @param firstId Instance ID.
     */
    void setFirstAnnunciationId(uint16_t firstId);

    /**
     * @brief Count the instance IDs used since boot.
     *
     * @return Number of annunciations raised.
     */
    uint16_t annunciationIdsUsed() const;

    /**
     * @brief Encode IDD Status (IDS 4.2).
     *
     * @return Characteristic value.
     */
    IdsPacket status() const;

    /**
     * @brief Encode IDD Status Changed (IDS 4.1).
     *
     * @return Characteristic value.
     */
    IdsPacket statusChanged() const;

    /**
     * @brief Encode IDD Annunciation Status (IDS 4.3): the most serious one that is not acknowledged.
     *
     * @details A snoozed one only comes after all others, so it cannot hide a new alarm.
     *
     * @return Characteristic value.
     */
    IdsPacket annunciation() const;

    /**
     * @brief Encode IDD Features (IDS 4.4).
     *
     * @return Characteristic value.
     */
    static IdsPacket features();

    /**
     * @brief Run an IDD Status Reader Control Point procedure (IDS 3.6).
     *
     * @param request Bytes written by the phone; at least an op code.
     * @param length Number of bytes in @p request.
     * @param now Wall-clock time in seconds, for the remaining TBR time.
     * @return Response to indicate. Empty if @p request holds no op code.
     */
    IdsPacket handleStatusReader(const uint8_t *request, size_t length, time_t now);

private:
    TherapyControlState therapyState() const;
    IdsPacket activeBolusIds() const;
    IdsPacket activeBolusDelivery(uint16_t bolusId, BolusValueSelection selection) const;
    IdsPacket activeBasalRate(time_t now) const;
    IdsPacket totalDailyInsulin() const;
    IdsPacket deliveredInsulin() const;
    bool isSnoozed(uint8_t index) const;
    template <typename Update> uint8_t apply(Update update);

    struct Snooze
    {
        uint16_t sequence{0U}; ///< Annunciation it belongs to.
        int64_t untilSec{0};   ///< Uptime; 0 for a free entry.
    };

    struct PhoneBolus
    {
        uint16_t requestNumber{0U};
        uint16_t bolusId{0U}; ///< 0 until the pump accepted it.
        bool isUnaccounted{false};
    };

    ActiveAnnunciations mAnnunciations{};
    PhoneBolus mPhoneBolus{};
    std::array<Snooze, ActiveAnnunciations::MAX_ACTIVE_ANNUNCIATIONS> mSnoozes{};
    TherapyControlState mDeviceTherapyState{TherapyControlState::UNDETERMINED};
    OperationalState mOperationalState{OperationalState::UNDETERMINED};
    uint16_t mStatusChangedFlags{0U};
    uint16_t mProgressBolusId{0U}; ///< Bolus that `mBolusDeliveredUnits` belongs to.
    float mBolusDeliveredUnits{0.0f};
    uint16_t mFirstAnnunciationId{0U};
};

#endif // IDS_READ_MODEL_H
