#ifndef IDS_COMMAND_HANDLER_H
#define IDS_COMMAND_HANDLER_H

#include "BasalProfileTransfer.h"
#include "IdsCommandCodec.h"
#include "IdsReadModel.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <pump/PumpServiceMessages.h>
#include <variant>

/// What a command asks of the rest of the pump. `std::monostate`: nothing.
using IdsCommandEvent = std::variant<std::monostate, BolusRequest, CancelBolus, TempBasalRequest, CancelTempBasal,
                                     StopTherapy, ResumeTherapy, BasalProfileUpdate, BasalTemplateRead,
                                     BasalTemplateActivate, BasalTemplateReset, AlarmSnooze, AlarmAcknowledge>;

/**
 * @brief Runs the procedures of the IDD Command Control Point (IDS 3.7), one at a time. No Bluetooth calls, no locking.
 */
class IdsCommandHandler
{
public:
    static constexpr size_t MAX_DATA_PACKETS = BasalProfile::MAX_SEGMENTS / BasalProfileRecord::MAX_BLOCKS;

    struct Outcome
    {
        IdsPacket response{};  ///< Empty while the pump still has to answer, see `onAnswer()`.
        size_t dataPackets{0}; ///< Number of `dataPacket()`s to notify before the response.
        IdsCommandEvent event{};
        bool enterFlightMode{false}; ///< True when `Set Flight Mode` succeeded and radio should disable after confirm.
    };

    /**
     * @brief Check whether a command answers with Command Data, so the phone must have notifications switched on.
     *
     * @param request Bytes written by the phone.
     * @param length Number of bytes in @p request.
     * @return True if the answer uses the IDD Command Data characteristic.
     */
    static bool usesCommandData(const uint8_t *request, size_t length);

    /**
     * @brief Check whether a command stops the therapy, which must also work while a history export runs.
     *
     * @param request Bytes written by the phone.
     * @param length Number of bytes in @p request.
     * @return True for Set Therapy Control State with Stop.
     */
    static bool isStop(const uint8_t *request, size_t length);

    /**
     * @brief Start a command. The previous one must be finished or abandoned.
     *
     * @param request Bytes written by the phone.
     * @param length Number of bytes in @p request.
     * @param model State of the pump as the phone sees it.
     * @param now Wall-clock time in seconds.
     * @return What to send to the phone and to the pump.
     */
    Outcome handle(const uint8_t *request, size_t length, const IdsReadModel &model, time_t now);

    /**
     * @brief Take the pump's answer to the running command.
     *
     * @param answer Answer from the pump, possibly to another sender or an abandoned command.
     * @param pump Last known state of the pump.
     * @return Response to indicate. Empty if the answer does not belong to the running command.
     */
    IdsPacket onAnswer(const RequestAnswer &answer, const PumpTherapySnapshot &pump);

    /**
     * @brief Finish a pending read with the requested template.
     * @param view Pump reply with one profile or a rejection.
     * @return Notifications and response, or an empty outcome for an unrelated reply.
     */
    Outcome onTemplateView(const BasalTemplateView &view);

    /**
     * @brief Check whether a command waits for an answer of the pump.
     */
    bool isWaiting() const
    {
        return mPendingOpCode != 0U;
    }

    /**
     * @brief Get a packet for the IDD Command Data characteristic.
     *
     * @param index Index below `Outcome::dataPackets`.
     * @return Packet to notify.
     */
    const IdsPacket &dataPacket(size_t index) const
    {
        return mData[index];
    }

    /**
     * @brief Drop an unfinished basal profile, because another procedure came in between (IDS 3.11.2).
     */
    void abortTransfer()
    {
        mTransfer.reset();
        mTransferTemplateNumber = 0U;
    }

    /**
     * @brief Forget the running command and an unfinished basal profile. A later answer of the pump is ignored.
     */
    void abandon();

private:
    RequestId startRequest(const IdsCommand &command);
    void run(const IdsCommand &command, const IdsReadModel &model, time_t now, Outcome &outcome);
    void answerAlarm(const IdsCommand &command, const IdsReadModel &model, Outcome &outcome);
    void query(const IdsCommand &command, const PumpTherapySnapshot &pump, Outcome &outcome);
    void changeTemplates(const IdsCommand &command, const PumpTherapySnapshot &pump, Outcome &outcome);
    void writeProfile(const IdsCommand &command, uint32_t revision, Outcome &outcome);
    CommandResponse readProfile(uint8_t templateNumber, const BasalProfile &profile, Outcome &outcome);
    IdsPacket templateStatus(const PumpTherapySnapshot &pump) const;

    BasalProfileTransfer mTransfer{};
    std::array<IdsPacket, MAX_DATA_PACKETS> mData{};
    uint16_t mPendingOpCode{0U};
    uint16_t mPendingAnnunciationId{0U};
    uint16_t mRequestNumber{0U};
    uint8_t mProfileFirstIndex{0U};
    uint8_t mPendingTemplateNumber{0U};
    uint8_t mPendingResetCount{0U};
    std::array<uint8_t, BasalProfileTemplates::COUNT> mPendingResetNumbers{};
    uint8_t mTransferTemplateNumber{0U};
    uint32_t mTransferRevision{0U};
};

#endif // IDS_COMMAND_HANDLER_H
