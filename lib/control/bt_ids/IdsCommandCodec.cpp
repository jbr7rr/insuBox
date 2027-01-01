#include "IdsCommandCodec.h"

#include <algorithm>
#include <cmath>
#include <utils/sfloat.h>
#include <zephyr/sys/byteorder.h>

namespace
{
    constexpr uint8_t BOLUS_ACTIVATION_TYPE_PRESENT = BIT(2);
    constexpr uint8_t BOLUS_REASONS = BIT(3) | BIT(4); // Correction and meal: allowed, but not used.
    constexpr uint8_t TBR_CONTEXT_PRESENT = BIT(1);
    constexpr uint8_t TBR_CHANGE = BIT(2);
    constexpr uint8_t PROFILE_END = BIT(0);
    constexpr uint8_t PROFILE_SECOND_BLOCK = BIT(1);
    constexpr uint8_t PROFILE_THIRD_BLOCK = BIT(2);
    constexpr uint8_t RECORD_SECOND_BLOCK = BIT(0);
    constexpr uint8_t RECORD_THIRD_BLOCK = BIT(1);
    constexpr size_t MAX_TEMPLATES = 14U;

    /// Reads the operand from front to back. Reading past the end gives 0 and makes `isDone()` false.
    class Reader
    {
    public:
        Reader(const uint8_t *data, size_t length) : mData(data), mLeft(length) {}

        uint8_t get8()
        {
            const uint8_t *at = take(sizeof(uint8_t));
            return (at != nullptr) ? *at : 0U;
        }

        uint16_t get16()
        {
            const uint8_t *at = take(sizeof(uint16_t));
            return (at != nullptr) ? sys_get_le16(at) : 0U;
        }

        float getSFloat()
        {
            return SFloat(get16()).toFloat();
        }

        /// True when exactly everything was read.
        bool isDone() const
        {
            return !mFailed && mLeft == 0U;
        }

    private:
        const uint8_t *take(size_t size)
        {
            if (mFailed || size > mLeft)
            {
                mFailed = true;
                return nullptr;
            }
            const uint8_t *at = mData;
            mData += size;
            mLeft -= size;
            return at;
        }

        const uint8_t *mData;
        size_t mLeft;
        bool mFailed{false};
    };

    CommandResponse parseTherapyState(Reader &reader, IdsCommand &command)
    {
        command.therapyState = static_cast<TherapyControlState>(reader.get8());
        // No Pause: it would deliver the missed insulin afterwards (IDS 4.2.1.1)
        const bool isSupported =
            command.therapyState == TherapyControlState::STOP || command.therapyState == TherapyControlState::RUN;
        return (reader.isDone() && isSupported) ? CommandResponse::SUCCESS : CommandResponse::INVALID_OPERAND;
    }

    bool isValid(BolusActivationType type)
    {
        return type == BolusActivationType::UNDETERMINED || type == BolusActivationType::MANUAL ||
               type == BolusActivationType::RECOMMENDED || type == BolusActivationType::RECOMMENDED_CHANGED ||
               type == BolusActivationType::COMMANDED;
    }

    bool isValid(TbrDeliveryContext context)
    {
        return context == TbrDeliveryContext::UNDETERMINED || context == TbrDeliveryContext::DEVICE_BASED ||
               context == TbrDeliveryContext::REMOTE_CONTROL || context == TbrDeliveryContext::AP_CONTROLLER;
    }

    CommandResponse parseBolus(Reader &reader, IdsCommand &command)
    {
        const uint8_t flags = reader.get8();
        const auto type = static_cast<BolusType>(reader.get8());
        command.bolusUnits = reader.getSFloat();
        const float extendedUnits = reader.getSFloat();
        const uint16_t minutes = reader.get16();
        if ((flags & BOLUS_ACTIVATION_TYPE_PRESENT) != 0U)
        {
            command.activationType = static_cast<BolusActivationType>(reader.get8());
        }
        const bool hasOnlyKnownFlags = (flags & ~(BOLUS_ACTIVATION_TYPE_PRESENT | BOLUS_REASONS)) == 0U;
        if (!reader.isDone() || !hasOnlyKnownFlags || type != BolusType::FAST || extendedUnits != 0.0f ||
            minutes != 0U || !isValid(command.activationType) || !std::isfinite(command.bolusUnits))
        {
            return CommandResponse::INVALID_OPERAND;
        }
        return (command.bolusUnits > 0.0f) ? CommandResponse::SUCCESS : CommandResponse::PARAMETER_OUT_OF_RANGE;
    }

    CommandResponse parseTbr(Reader &reader, IdsCommand &command)
    {
        const uint8_t flags = reader.get8();
        const auto type = static_cast<TbrType>(reader.get8());
        command.tbrRateUph = reader.getSFloat();
        command.tbrMinutes = reader.get16();
        command.changesTbr = (flags & TBR_CHANGE) != 0U;
        auto context = TbrDeliveryContext::UNDETERMINED;
        if ((flags & TBR_CONTEXT_PRESENT) != 0U)
        {
            context = static_cast<TbrDeliveryContext>(reader.get8());
        }
        const bool hasOnlyKnownFlags = (flags & ~(TBR_CONTEXT_PRESENT | TBR_CHANGE)) == 0U;
        if (!reader.isDone() || !hasOnlyKnownFlags || type != TbrType::ABSOLUTE || !isValid(context) ||
            !std::isfinite(command.tbrRateUph))
        {
            return CommandResponse::INVALID_OPERAND;
        }
        const bool isInRange = command.tbrRateUph >= 0.0f && command.tbrMinutes > 0U &&
                               command.tbrMinutes <= TempBasalRate::MAX_DURATION_MINUTES;
        return isInRange ? CommandResponse::SUCCESS : CommandResponse::PARAMETER_OUT_OF_RANGE;
    }

    CommandResponse parseProfileRecord(Reader &reader, IdsCommand &command)
    {
        const uint8_t flags = reader.get8();
        const bool hasSecond = (flags & PROFILE_SECOND_BLOCK) != 0U;
        const bool hasThird = (flags & PROFILE_THIRD_BLOCK) != 0U;
        const bool areFlagsValid =
            (flags & ~(PROFILE_END | PROFILE_SECOND_BLOCK | PROFILE_THIRD_BLOCK)) == 0U && (hasSecond || !hasThird);
        command.templateNumber = reader.get8();
        const bool isKnownTemplate = BasalProfileTemplates::isValidTemplateNumber(command.templateNumber);

        BasalProfileRecord &record = command.profileRecord;
        record.isLast = (flags & PROFILE_END) != 0U;
        record.firstIndex = reader.get8();
        record.count = static_cast<uint8_t>(1U + (hasSecond ? 1U : 0U) + (hasThird ? 1U : 0U));
        bool isFinite = true;
        bool isInRange = isKnownTemplate && record.firstIndex >= 1U &&
                         record.firstIndex - 1U + record.count <= BasalProfile::MAX_SEGMENTS;
        for (uint8_t i = 0U; i < record.count; ++i)
        {
            BasalProfileRecord::Block &block = record.blocks[i];
            block.minutes = reader.get16();
            block.rateUph = reader.getSFloat();
            isFinite = isFinite && std::isfinite(block.rateUph);
            isInRange = isInRange && block.minutes > 0U && block.minutes <= BasalProfile::MINUTES_PER_DAY &&
                        block.rateUph >= 0.0f;
        }
        if (!reader.isDone() || !areFlagsValid || !isFinite)
        {
            return CommandResponse::INVALID_OPERAND;
        }
        return isInRange ? CommandResponse::SUCCESS : CommandResponse::PARAMETER_OUT_OF_RANGE;
    }

    CommandResponse parseTemplateList(Reader &reader, IdsCommand &command)
    {
        const uint8_t count = reader.get8();
        if (count == 0U || count > MAX_TEMPLATES)
        {
            return CommandResponse::INVALID_OPERAND;
        }
        uint8_t seenMask = 0U;
        for (uint8_t i = 0U; i < count; ++i)
        {
            const uint8_t templateNumber = reader.get8();
            if (!BasalProfileTemplates::isValidTemplateNumber(templateNumber))
            {
                command.hasUnknownTemplate = true;
                continue;
            }
            const uint8_t bit = static_cast<uint8_t>(1U << (templateNumber - 1U));
            if ((seenMask & bit) != 0U)
            {
                command.hasDuplicateTemplate = true;
                continue;
            }
            seenMask = static_cast<uint8_t>(seenMask | bit);
            if (command.templateCount < command.templateNumbers.size())
            {
                command.templateNumbers[command.templateCount] = templateNumber;
                ++command.templateCount;
            }
        }
        return reader.isDone() ? CommandResponse::SUCCESS : CommandResponse::INVALID_OPERAND;
    }

    CommandResponse parseOperand(Reader &reader, IdsCommand &command)
    {
        switch (static_cast<CommandOpCode>(command.opCode))
        {
        case CommandOpCode::SET_THERAPY_CONTROL_STATE:
            return parseTherapyState(reader, command);
        case CommandOpCode::SET_BOLUS:
            return parseBolus(reader, command);
        case CommandOpCode::CANCEL_BOLUS:
            command.bolusId = reader.get16();
            break;
        case CommandOpCode::SNOOZE_ANNUNCIATION:
        case CommandOpCode::CONFIRM_ANNUNCIATION:
            command.annunciationId = reader.get16();
            break;
        case CommandOpCode::SET_TBR:
            return parseTbr(reader, command);
        case CommandOpCode::WRITE_BASAL_PROFILE:
            return parseProfileRecord(reader, command);
        case CommandOpCode::READ_BASAL_PROFILE:
            command.templateNumber = reader.get8();
            if (reader.isDone() && !BasalProfileTemplates::isValidTemplateNumber(command.templateNumber))
            {
                return CommandResponse::PARAMETER_OUT_OF_RANGE;
            }
            break;
        case CommandOpCode::RESET_TEMPLATE_STATUS:
        case CommandOpCode::ACTIVATE_PROFILE_TEMPLATES:
            return parseTemplateList(reader, command);
        case CommandOpCode::CANCEL_TBR:
        case CommandOpCode::GET_AVAILABLE_BOLUSES:
        case CommandOpCode::GET_TEMPLATE_STATUS:
        case CommandOpCode::GET_ACTIVATED_PROFILE_TEMPLATES:
            break; // No operand
        default:
            return CommandResponse::OP_CODE_NOT_SUPPORTED;
        }
        return reader.isDone() ? CommandResponse::SUCCESS : CommandResponse::INVALID_OPERAND;
    }
} // namespace

IdsCommand ids_command_codec::parse(const uint8_t *data, size_t length)
{
    IdsCommand command{};
    if (data == nullptr || length < OP_CODE_LENGTH)
    {
        command.result = CommandResponse::INVALID_OPERAND;
        return command;
    }
    Reader reader(data, length);
    command.opCode = reader.get16();
    command.result = parseOperand(reader, command);
    return command;
}

IdsPacket ids_command_codec::responseCode(uint16_t requestOpCode, CommandResponse response)
{
    IdsPacket packet{};
    packet.add16(static_cast<uint16_t>(CommandOpCode::RESPONSE_CODE));
    packet.add16(requestOpCode);
    packet.add8(static_cast<uint8_t>(response));
    return packet;
}

CommandResponse ids_command_codec::toResponse(SafetyRejectReason reason, bool isSecondBolus)
{
    switch (reason)
    {
    case SafetyRejectReason::NONE:
        return CommandResponse::SUCCESS;
    case SafetyRejectReason::INVALID_INPUT:
        return CommandResponse::INVALID_OPERAND;
    case SafetyRejectReason::BELOW_MIN_BOLUS:
    case SafetyRejectReason::EXCEEDS_MAX_SINGLE_BOLUS:
    case SafetyRejectReason::EXCEEDS_MAX_BASAL_RATE:
    case SafetyRejectReason::EXCEEDS_MAX_HOURLY_DELIVERY:
        return CommandResponse::PARAMETER_OUT_OF_RANGE;
    case SafetyRejectReason::PUMP_BUSY:
        return isSecondBolus ? CommandResponse::MAXIMUM_BOLUS_NUMBER_REACHED : CommandResponse::PROCEDURE_NOT_COMPLETED;
    case SafetyRejectReason::STORAGE_ERROR:
    case SafetyRejectReason::CANCELED:
    case SafetyRejectReason::REQUEST_TOO_OLD:
        return CommandResponse::PROCEDURE_NOT_COMPLETED;
    default:
        return CommandResponse::PROCEDURE_NOT_APPLICABLE;
    }
}

IdsPacket ids_command_codec::basalProfileRecord(uint8_t templateNumber, const BasalProfile &profile, uint8_t firstBlock)
{
    const uint8_t end = std::min<uint8_t>(profile.segmentCount, firstBlock + BasalProfileRecord::MAX_BLOCKS);
    const uint8_t count = (end > firstBlock) ? end - firstBlock : 0U;
    IdsPacket packet{};
    packet.add16(static_cast<uint16_t>(CommandOpCode::READ_BASAL_PROFILE_RESPONSE));
    packet.add8(((count > 1U) ? RECORD_SECOND_BLOCK : 0U) | ((count > 2U) ? RECORD_THIRD_BLOCK : 0U));
    packet.add8(templateNumber);
    packet.add8(firstBlock + 1U);
    for (uint8_t i = firstBlock; i < end; ++i)
    {
        const uint16_t stop =
            (i + 1U < profile.segmentCount) ? profile.segments[i + 1U].startMinuteOfDay : BasalProfile::MINUTES_PER_DAY;
        packet.add16(stop - profile.segments[i].startMinuteOfDay);
        packet.add16(SFloat(profile.segments[i].rateUph).value());
    }
    return packet;
}
