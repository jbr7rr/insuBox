#include "IdsCommandHandler.h"

#include <zephyr/sys/byteorder.h>

namespace
{
    constexpr uint8_t FAST_BOLUS_AVAILABLE = BIT(0);
    constexpr uint8_t PROFILE_COMPLETED = BIT(0);
    constexpr uint8_t TEMPLATE_CONFIGURABLE = BIT(0);
    constexpr uint8_t TEMPLATE_CONFIGURED = BIT(1);

    IdsPacket withId(CommandOpCode opCode, uint16_t id)
    {
        IdsPacket packet{};
        packet.add16(static_cast<uint16_t>(opCode));
        packet.add16(id);
        return packet;
    }

    IdsPacket profileWritten(uint8_t flags, uint8_t firstIndex)
    {
        IdsPacket packet{};
        packet.add16(static_cast<uint16_t>(CommandOpCode::WRITE_BASAL_PROFILE_RESPONSE));
        packet.add8(flags);
        packet.add8(ids_command_codec::BASAL_PROFILE_NUMBER);
        packet.add8(firstIndex);
        return packet;
    }

    /// The pump's only profile is always the active one, once it exists.
    IdsPacket activeTemplates(CommandOpCode opCode, bool isConfigured)
    {
        IdsPacket packet{};
        packet.add16(static_cast<uint16_t>(opCode));
        packet.add8(isConfigured ? 1U : 0U);
        if (isConfigured)
        {
            packet.add8(ids_command_codec::BASAL_PROFILE_NUMBER);
        }
        return packet;
    }

    IdsPacket availableBoluses(const PumpTherapySnapshot &pump)
    {
        const bool isAvailable = pump.deliveryReady && pump.activeMode == PumpActiveMode::IDLE;
        IdsPacket packet{};
        packet.add16(static_cast<uint16_t>(CommandOpCode::GET_AVAILABLE_BOLUSES_RESPONSE));
        packet.add8(isAvailable ? FAST_BOLUS_AVAILABLE : 0U);
        return packet;
    }
} // namespace

bool IdsCommandHandler::usesCommandData(const uint8_t *request, size_t length)
{
    if (request == nullptr || length < ids_command_codec::OP_CODE_LENGTH)
    {
        return false;
    }
    const auto opCode = static_cast<CommandOpCode>(sys_get_le16(request));
    return opCode == CommandOpCode::READ_BASAL_PROFILE || opCode == CommandOpCode::GET_TEMPLATE_STATUS;
}

bool IdsCommandHandler::isStop(const uint8_t *request, size_t length)
{
    return request != nullptr && length == ids_command_codec::OP_CODE_LENGTH + 1U &&
           sys_get_le16(request) == static_cast<uint16_t>(CommandOpCode::SET_THERAPY_CONTROL_STATE) &&
           request[ids_command_codec::OP_CODE_LENGTH] == static_cast<uint8_t>(TherapyControlState::STOP);
}

void IdsCommandHandler::abandon()
{
    mPendingOpCode = 0U;
    mPendingAnnunciationId = 0U;
    mTransfer.reset();
}

RequestId IdsCommandHandler::startRequest(const IdsCommand &command)
{
    ++mRequestNumber;
    mPendingOpCode = command.opCode;
    return RequestId{RequestSource::PHONE, mRequestNumber};
}

IdsCommandHandler::Outcome IdsCommandHandler::handle(const uint8_t *request, size_t length, const IdsReadModel &model,
                                                     time_t now)
{
    Outcome outcome{};
    const IdsCommand command = ids_command_codec::parse(request, length);
    const bool isProfileWrite = command.opCode == static_cast<uint16_t>(CommandOpCode::WRITE_BASAL_PROFILE);
    if (!isProfileWrite || command.result != CommandResponse::SUCCESS)
    {
        mTransfer.reset();
    }
    if (command.result != CommandResponse::SUCCESS)
    {
        outcome.response = ids_command_codec::responseCode(command.opCode, command.result);
        return outcome;
    }
    run(command, model, now, outcome);
    return outcome;
}

void IdsCommandHandler::run(const IdsCommand &command, const IdsReadModel &model, time_t now, Outcome &outcome)
{
    switch (static_cast<CommandOpCode>(command.opCode))
    {
    case CommandOpCode::SET_THERAPY_CONTROL_STATE:
        if (command.therapyState == TherapyControlState::STOP)
        {
            outcome.event = StopTherapy{startRequest(command)};
        }
        else
        {
            outcome.event = ResumeTherapy{startRequest(command)};
        }
        return;
    case CommandOpCode::SET_BOLUS:
        if (model.isBolusUnaccounted())
        {
            // Maybe the same bolus again, after the phone lost the answer
            outcome.response =
                ids_command_codec::responseCode(command.opCode, CommandResponse::PROCEDURE_NOT_COMPLETED);
            return;
        }
        outcome.event = BolusRequest{command.bolusUnits, now, startRequest(command), command.activationType};
        return;
    case CommandOpCode::CANCEL_BOLUS:
        outcome.event = CancelBolus{command.bolusId, startRequest(command)};
        return;
    case CommandOpCode::SET_TBR:
        outcome.event = TempBasalRequest{command.tbrRateUph, command.tbrMinutes, now, startRequest(command),
                                         command.changesTbr ? TempBasalStart::CHANGE_ONLY : TempBasalStart::NEW_ONLY};
        return;
    case CommandOpCode::CANCEL_TBR:
        outcome.event = CancelTempBasal{startRequest(command)};
        return;
    case CommandOpCode::WRITE_BASAL_PROFILE:
        writeProfile(command, outcome);
        return;
    case CommandOpCode::SNOOZE_ANNUNCIATION:
    case CommandOpCode::CONFIRM_ANNUNCIATION:
        answerAlarm(command, model, outcome);
        return;
    default:
        query(command, model.pump(), outcome);
        return;
    }
}

void IdsCommandHandler::answerAlarm(const IdsCommand &command, const IdsReadModel &model, Outcome &outcome)
{
    const auto alarm = model.findAnnunciation(command.annunciationId);
    if (!alarm.has_value())
    {
        outcome.response = ids_command_codec::responseCode(command.opCode, CommandResponse::PROCEDURE_NOT_APPLICABLE);
        return;
    }
    mPendingAnnunciationId = command.annunciationId;
    if (command.opCode == static_cast<uint16_t>(CommandOpCode::SNOOZE_ANNUNCIATION))
    {
        outcome.event = AlarmSnooze{*alarm, startRequest(command)};
    }
    else
    {
        outcome.event = AlarmAcknowledge{*alarm, startRequest(command)};
    }
}

void IdsCommandHandler::query(const IdsCommand &command, const PumpTherapySnapshot &pump, Outcome &outcome)
{
    const bool hasProfile = pump.basalProfile.segmentCount > 0U;
    CommandResponse result = CommandResponse::PROCEDURE_NOT_APPLICABLE;
    switch (static_cast<CommandOpCode>(command.opCode))
    {
    case CommandOpCode::GET_AVAILABLE_BOLUSES:
        outcome.response = availableBoluses(pump);
        return;
    case CommandOpCode::GET_ACTIVATED_PROFILE_TEMPLATES:
        outcome.response = activeTemplates(CommandOpCode::GET_ACTIVATED_PROFILE_TEMPLATES_RESPONSE, hasProfile);
        return;
    case CommandOpCode::ACTIVATE_PROFILE_TEMPLATES:
        if (command.isBasalProfileTemplate && hasProfile)
        {
            outcome.response = activeTemplates(CommandOpCode::ACTIVATE_PROFILE_TEMPLATES_RESPONSE, true);
            return;
        }
        break;
    case CommandOpCode::READ_BASAL_PROFILE:
        result = readProfile(pump.basalProfile, outcome);
        break;
    case CommandOpCode::GET_TEMPLATE_STATUS:
        mData[0] = templateStatus(pump);
        outcome.dataPackets = 1U;
        result = CommandResponse::SUCCESS;
        break;
    default:
        break; // Resetting the template: the active one cannot be reset (IDS 3.7.2.18)
    }
    outcome.response = ids_command_codec::responseCode(command.opCode, result);
}

void IdsCommandHandler::writeProfile(const IdsCommand &command, Outcome &outcome)
{
    const BasalProfileRecord &record = command.profileRecord;
    BasalProfileUpdate update{};
    if (!mTransfer.add(record) || (record.isLast && !mTransfer.finish(update.profile)))
    {
        outcome.response = ids_command_codec::responseCode(command.opCode, CommandResponse::PLAUSIBILITY_CHECK_FAILED);
        return;
    }
    if (!record.isLast)
    {
        outcome.response = profileWritten(0U, record.firstIndex);
        return;
    }
    mProfileFirstIndex = record.firstIndex;
    update.request = startRequest(command);
    outcome.event = update;
}

CommandResponse IdsCommandHandler::readProfile(const BasalProfile &profile, Outcome &outcome)
{
    if (profile.segmentCount == 0U || profile.segmentCount > BasalProfile::MAX_SEGMENTS)
    {
        return CommandResponse::PROCEDURE_NOT_APPLICABLE;
    }
    for (uint8_t block = 0U; block < profile.segmentCount; block += BasalProfileRecord::MAX_BLOCKS)
    {
        mData[outcome.dataPackets] = ids_command_codec::basalProfileRecord(profile, block);
        ++outcome.dataPackets;
    }
    return CommandResponse::SUCCESS;
}

IdsPacket IdsCommandHandler::templateStatus(const PumpTherapySnapshot &pump) const
{
    IdsPacket packet{};
    packet.add16(static_cast<uint16_t>(CommandOpCode::GET_TEMPLATE_STATUS_RESPONSE));
    packet.add8(static_cast<uint8_t>(TemplateType::BASAL_RATE_PROFILE));
    packet.add8(ids_command_codec::BASAL_PROFILE_NUMBER);
    packet.add8(1U); // Number of templates
    packet.add8(BasalProfile::MAX_SEGMENTS);
    packet.add8(TEMPLATE_CONFIGURABLE | ((pump.basalProfile.segmentCount > 0U) ? TEMPLATE_CONFIGURED : 0U));
    return packet;
}

IdsPacket IdsCommandHandler::onAnswer(const RequestAnswer &answer, const PumpTherapySnapshot &pump)
{
    if (!isWaiting() || answer.request.source != RequestSource::PHONE || answer.request.number != mRequestNumber)
    {
        return {};
    }
    const uint16_t opCode = mPendingOpCode;
    const uint16_t annunciationId = mPendingAnnunciationId;
    mPendingOpCode = 0U;
    mPendingAnnunciationId = 0U;
    if (!answer.accepted)
    {
        // The pump is also busy during a basal dose or with a full queue
        const bool isSecondBolus = answer.kind == RequestKind::BOLUS && pump.activeBolusId != 0U;
        return ids_command_codec::responseCode(opCode, ids_command_codec::toResponse(answer.reason, isSecondBolus));
    }
    switch (static_cast<CommandOpCode>(opCode))
    {
    case CommandOpCode::SET_BOLUS:
        return withId(CommandOpCode::SET_BOLUS_RESPONSE, answer.bolusId);
    case CommandOpCode::CANCEL_BOLUS:
        return withId(CommandOpCode::CANCEL_BOLUS_RESPONSE, answer.bolusId);
    case CommandOpCode::WRITE_BASAL_PROFILE:
        return profileWritten(PROFILE_COMPLETED, mProfileFirstIndex);
    case CommandOpCode::SNOOZE_ANNUNCIATION:
        return withId(CommandOpCode::SNOOZE_ANNUNCIATION_RESPONSE, annunciationId);
    case CommandOpCode::CONFIRM_ANNUNCIATION:
        return withId(CommandOpCode::CONFIRM_ANNUNCIATION_RESPONSE, annunciationId);
    default:
        return ids_command_codec::responseCode(opCode, CommandResponse::SUCCESS);
    }
}
