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

    IdsPacket profileWritten(uint8_t flags, uint8_t templateNumber, uint8_t firstIndex)
    {
        IdsPacket packet{};
        packet.add16(static_cast<uint16_t>(CommandOpCode::WRITE_BASAL_PROFILE_RESPONSE));
        packet.add8(flags);
        packet.add8(templateNumber);
        packet.add8(firstIndex);
        return packet;
    }

    IdsPacket templateList(CommandOpCode opCode, uint8_t count,
                           const std::array<uint8_t, BasalProfileTemplates::COUNT> &numbers)
    {
        IdsPacket packet{};
        packet.add16(static_cast<uint16_t>(opCode));
        packet.add8(count);
        for (uint8_t i = 0U; i < count && i < numbers.size(); ++i)
        {
            packet.add8(numbers[i]);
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
    abortTransfer();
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
        abortTransfer();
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
    case CommandOpCode::SET_FLIGHT_MODE:
        outcome.response = ids_command_codec::responseCode(command.opCode, CommandResponse::SUCCESS);
        outcome.enterFlightMode = true;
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
        writeProfile(command, model.pump().basalTemplateRevision, outcome);
        return;
    case CommandOpCode::ACTIVATE_PROFILE_TEMPLATES:
    case CommandOpCode::RESET_TEMPLATE_STATUS:
        changeTemplates(command, model.pump(), outcome);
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
    auto result = CommandResponse::PROCEDURE_NOT_APPLICABLE;
    switch (static_cast<CommandOpCode>(command.opCode))
    {
    case CommandOpCode::GET_AVAILABLE_BOLUSES:
        outcome.response = availableBoluses(pump);
        return;
    case CommandOpCode::GET_ACTIVATED_PROFILE_TEMPLATES:
        outcome.response = templateList(CommandOpCode::GET_ACTIVATED_PROFILE_TEMPLATES_RESPONSE,
                                        pump.activeBasalTemplate != 0U ? 1U : 0U, {pump.activeBasalTemplate});
        return;
    case CommandOpCode::READ_BASAL_PROFILE:
        if ((pump.configuredBasalTemplates & BasalProfileTemplates::maskFor(command.templateNumber)) == 0U)
        {
            break;
        }
        mPendingTemplateNumber = command.templateNumber;
        outcome.event = BasalTemplateRead{command.templateNumber, startRequest(command)};
        return;
    case CommandOpCode::GET_TEMPLATE_STATUS:
        mData[0] = templateStatus(pump);
        outcome.dataPackets = 1U;
        result = CommandResponse::SUCCESS;
        break;
    default:
        break;
    }
    outcome.response = ids_command_codec::responseCode(command.opCode, result);
}

void IdsCommandHandler::changeTemplates(const IdsCommand &command, const PumpTherapySnapshot &pump, Outcome &outcome)
{
    const bool activate = command.opCode == static_cast<uint16_t>(CommandOpCode::ACTIVATE_PROFILE_TEMPLATES);
    const bool includesActive = (command.templateMask & BasalProfileTemplates::maskFor(pump.activeBasalTemplate)) != 0U;
    if ((command.templateMask & pump.configuredBasalTemplates) != command.templateMask ||
        (activate ? command.templateCount != 1U : includesActive))
    {
        outcome.response = ids_command_codec::responseCode(command.opCode, CommandResponse::PROCEDURE_NOT_APPLICABLE);
        return;
    }
    if (activate)
    {
        mPendingTemplateNumber = command.templateNumbers[0];
        outcome.event = BasalTemplateActivate{mPendingTemplateNumber, startRequest(command)};
        return;
    }
    mPendingResetCount = command.templateCount;
    mPendingResetNumbers = command.templateNumbers;
    outcome.event = BasalTemplateReset{command.templateMask, startRequest(command)};
}

void IdsCommandHandler::writeProfile(const IdsCommand &command, uint32_t revision, Outcome &outcome)
{
    if (mTransferTemplateNumber == 0U)
    {
        mTransferTemplateNumber = command.templateNumber;
        mTransferRevision = revision;
    }
    const BasalProfileRecord &record = command.profileRecord;
    BasalProfileUpdate update{};
    if (command.templateNumber != mTransferTemplateNumber || !mTransfer.add(record) ||
        (record.isLast && !mTransfer.finish(update.profile)))
    {
        abortTransfer();
        outcome.response = ids_command_codec::responseCode(command.opCode, CommandResponse::PLAUSIBILITY_CHECK_FAILED);
        return;
    }
    if (!record.isLast)
    {
        outcome.response = profileWritten(0U, command.templateNumber, record.firstIndex);
        return;
    }
    mTransferTemplateNumber = 0U;
    mPendingTemplateNumber = command.templateNumber;
    mProfileFirstIndex = record.firstIndex;
    update.templateNumber = command.templateNumber;
    update.expectedRevision = mTransferRevision;
    update.request = startRequest(command);
    outcome.event = update;
}

CommandResponse IdsCommandHandler::readProfile(uint8_t templateNumber, const BasalProfile &profile, Outcome &outcome)
{
    if (profile.segmentCount == 0U || profile.segmentCount > BasalProfile::MAX_SEGMENTS)
    {
        return CommandResponse::PROCEDURE_NOT_APPLICABLE;
    }
    for (uint8_t block = 0U; block < profile.segmentCount; block += BasalProfileRecord::MAX_BLOCKS)
    {
        mData[outcome.dataPackets] = ids_command_codec::basalProfileRecord(templateNumber, profile, block);
        ++outcome.dataPackets;
    }
    return CommandResponse::SUCCESS;
}

IdsPacket IdsCommandHandler::templateStatus(const PumpTherapySnapshot &pump) const
{
    IdsPacket packet{};
    packet.add16(static_cast<uint16_t>(CommandOpCode::GET_TEMPLATE_STATUS_RESPONSE));
    packet.add8(static_cast<uint8_t>(TemplateType::BASAL_RATE_PROFILE));
    packet.add8(BasalProfileTemplates::DEFAULT_TEMPLATE_NUMBER);
    packet.add8(BasalProfileTemplates::COUNT);
    packet.add8(BasalProfile::MAX_SEGMENTS);
    uint8_t flags = 0U;
    for (uint8_t i = 0U; i < BasalProfileTemplates::COUNT; ++i)
    {
        const bool configured = (pump.configuredBasalTemplates & BIT(i)) != 0U;
        flags |= (TEMPLATE_CONFIGURABLE | (configured ? TEMPLATE_CONFIGURED : 0U)) << (2U * i);
    }
    packet.add8(flags);
    return packet;
}

IdsCommandHandler::Outcome IdsCommandHandler::onTemplateView(const BasalTemplateView &view)
{
    Outcome outcome{};
    if (mPendingOpCode != static_cast<uint16_t>(CommandOpCode::READ_BASAL_PROFILE) ||
        view.request.source != RequestSource::PHONE || view.request.number != mRequestNumber ||
        view.templateNumber != mPendingTemplateNumber)
    {
        return outcome;
    }
    const auto result = view.accepted ? readProfile(view.templateNumber, view.profile, outcome)
                                      : (view.reason == SafetyRejectReason::INVALID_INPUT
                                             ? CommandResponse::PROCEDURE_NOT_APPLICABLE
                                             : ids_command_codec::toResponse(view.reason, false));
    outcome.response = ids_command_codec::responseCode(mPendingOpCode, result);
    mPendingOpCode = 0U;
    return outcome;
}

IdsPacket IdsCommandHandler::onAnswer(const RequestAnswer &answer, const PumpTherapySnapshot &pump)
{
    if (!isWaiting() || mPendingOpCode == static_cast<uint16_t>(CommandOpCode::READ_BASAL_PROFILE) ||
        answer.request.source != RequestSource::PHONE || answer.request.number != mRequestNumber)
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
        if (answer.reason == SafetyRejectReason::INVALID_INPUT &&
            (opCode == static_cast<uint16_t>(CommandOpCode::ACTIVATE_PROFILE_TEMPLATES) ||
             opCode == static_cast<uint16_t>(CommandOpCode::RESET_TEMPLATE_STATUS)))
        {
            return ids_command_codec::responseCode(opCode, CommandResponse::PROCEDURE_NOT_APPLICABLE);
        }
        return ids_command_codec::responseCode(opCode, ids_command_codec::toResponse(answer.reason, isSecondBolus));
    }
    switch (static_cast<CommandOpCode>(opCode))
    {
    case CommandOpCode::SET_BOLUS:
        return withId(CommandOpCode::SET_BOLUS_RESPONSE, answer.bolusId);
    case CommandOpCode::CANCEL_BOLUS:
        return withId(CommandOpCode::CANCEL_BOLUS_RESPONSE, answer.bolusId);
    case CommandOpCode::WRITE_BASAL_PROFILE:
        return profileWritten(PROFILE_COMPLETED, mPendingTemplateNumber, mProfileFirstIndex);
    case CommandOpCode::ACTIVATE_PROFILE_TEMPLATES:
        return templateList(CommandOpCode::ACTIVATE_PROFILE_TEMPLATES_RESPONSE, 1U, {mPendingTemplateNumber});
    case CommandOpCode::RESET_TEMPLATE_STATUS:
        return templateList(CommandOpCode::RESET_TEMPLATE_STATUS_RESPONSE, mPendingResetCount, mPendingResetNumbers);
    case CommandOpCode::SNOOZE_ANNUNCIATION:
        return withId(CommandOpCode::SNOOZE_ANNUNCIATION_RESPONSE, annunciationId);
    case CommandOpCode::CONFIRM_ANNUNCIATION:
        return withId(CommandOpCode::CONFIRM_ANNUNCIATION_RESPONSE, annunciationId);
    default:
        return ids_command_codec::responseCode(opCode, CommandResponse::SUCCESS);
    }
}
