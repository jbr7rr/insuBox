#include "IdsReadModel.h"
#include "IdsCommandCodec.h"

#include <algorithm>
#include <cmath>
#include <utils/sfloat.h>
#include <zephyr/sys/byteorder.h>

namespace
{
    constexpr uint16_t SFLOAT_NAN = 0x07FF;
    constexpr uint16_t VALID_STATUS_FLAGS = 0x00FF;
    constexpr uint8_t RESERVOIR_ATTACHED = BIT(0);
    constexpr uint8_t ANNUNCIATION_PRESENT = BIT(0);
    constexpr uint8_t TBR_PRESENT = BIT(0);
    constexpr uint8_t BOLUS_ACTIVATION_TYPE_PRESENT = BIT(2);
    constexpr float INSULIN_CONCENTRATION = 100.0f;
    constexpr size_t OP_CODE_LENGTH = ids_command_codec::OP_CODE_LENGTH;
    constexpr time_t SECONDS_PER_MINUTE = 60;

    struct BasalState
    {
        bool running;
        uint8_t templateNumber;
        float scheduledRateUph;
        float effectiveRateUph;
        TempBasalRate tbr;
    };

    bool isSameBasal(const BasalState &a, const BasalState &b)
    {
        return a.running == b.running && a.templateNumber == b.templateNumber &&
               a.scheduledRateUph == b.scheduledRateUph && a.effectiveRateUph == b.effectiveRateUph &&
               a.tbr.active == b.tbr.active && a.tbr.startTimestamp == b.tbr.startTimestamp &&
               a.tbr.endTimestamp == b.tbr.endTimestamp;
    }

    uint16_t minutesRoundedUp(time_t seconds)
    {
        const time_t minutes = (std::max<time_t>(seconds, 0) + SECONDS_PER_MINUTE - 1) / SECONDS_PER_MINUTE;
        return static_cast<uint16_t>(std::min<time_t>(minutes, UINT16_MAX));
    }

    bool isSameTotal(const InsulinTotals &a, const InsulinTotals &b)
    {
        return a.bolusUnits == b.bolusUnits && a.basalUnits == b.basalUnits;
    }

    /**
     * @brief Encode an amount as IEEE-11073 FLOAT with two decimals. Starts again from 0 at 80,000 U (IDS 3.6.2.7).
     */
    uint32_t encodeDelivered(float units)
    {
        constexpr double ROLLOVER_UNITS = 80000.0;
        constexpr uint32_t EXPONENT_MINUS_2 = 0xFE000000U;
        if (!std::isfinite(units) || units < 0.0f)
        {
            return 0x007FFFFFU; // NaN
        }
        const double sinceRollover = std::fmod(static_cast<double>(units), ROLLOVER_UNITS);
        return EXPONENT_MINUS_2 | static_cast<uint32_t>(std::lround(sinceRollover * 100.0));
    }

    IdsPacket responseCode(uint16_t requestOpCode, StatusReaderResponse result)
    {
        IdsPacket packet{};
        packet.add16(static_cast<uint16_t>(StatusReaderOpCode::RESPONSE_CODE));
        packet.add16(requestOpCode);
        packet.add8(static_cast<uint8_t>(result));
        return packet;
    }

    bool dependsOnBolus(StatusReaderOpCode opCode)
    {
        return opCode == StatusReaderOpCode::GET_ACTIVE_BOLUS_IDS ||
               opCode == StatusReaderOpCode::GET_ACTIVE_BOLUS_DELIVERY ||
               opCode == StatusReaderOpCode::GET_TOTAL_DAILY_INSULIN ||
               opCode == StatusReaderOpCode::GET_DELIVERED_INSULIN;
    }
} // namespace

void IdsPacket::add8(uint8_t value)
{
    if (length < data.size())
    {
        data[length] = value;
        ++length;
    }
}

void IdsPacket::add16(uint16_t value)
{
    if (length + sizeof(value) <= data.size())
    {
        sys_put_le16(value, &data[length]);
        length += sizeof(value);
    }
}

void IdsPacket::add32(uint32_t value)
{
    if (length + sizeof(value) <= data.size())
    {
        sys_put_le32(value, &data[length]);
        length += sizeof(value);
    }
}

bool IdsPacket::operator==(const IdsPacket &other) const
{
    return length == other.length && data == other.data;
}

template <typename Update> uint8_t IdsReadModel::apply(Update update)
{
    const auto basal = [this]() {
        return BasalState{therapyState() == TherapyControlState::RUN, mPump.activeBasalTemplate,
                          mPump.scheduledBasalRateUph, mPump.effectiveBasalRateUph, mPump.activeTbr};
    };
    const IdsPacket oldStatus = status();
    const IdsPacket oldAnnunciation = annunciation();
    const BasalState oldBasal = basal();
    const TherapyControlState oldTherapy = therapyState();
    const OperationalState oldOperational = mPump.operationalState;
    const InsulinTotals oldToday = mPump.today;
    const InsulinTotals oldDelivered = mPump.delivered;
    const uint16_t oldBolusId = mPump.activeBolusId;
    const uint32_t oldHistory = mPump.nextHistorySequence;
    const bool oldTodayValid = mPump.todayValid;
    const bool oldDeliveredValid = mPump.deliveredValid;

    update();

    const IdsPacket newStatus = status();
    uint16_t flags = 0U;
    const auto setIf = [&flags](bool changed, StatusChangedFlags flag) {
        flags |= changed ? static_cast<uint16_t>(flag) : 0U;
    };
    setIf(therapyState() != oldTherapy, StatusChangedFlags::THERAPY_CONTROL_STATE_CHANGED);
    setIf(mPump.operationalState != oldOperational, StatusChangedFlags::OPERATIONAL_STATE_CHANGED);
    // Everything after the two states belongs to the reservoir.
    setIf(!std::equal(newStatus.data.begin() + 2, newStatus.data.end(), oldStatus.data.begin() + 2),
          StatusChangedFlags::RESERVOIR_CHANGED);
    const bool annunciationChanged = !(annunciation() == oldAnnunciation);
    setIf(annunciationChanged, StatusChangedFlags::ANNUNCIATION_CHANGED);
    setIf(!isSameTotal(mPump.today, oldToday) || !isSameTotal(mPump.delivered, oldDelivered) ||
              mPump.todayValid != oldTodayValid || mPump.deliveredValid != oldDeliveredValid,
          StatusChangedFlags::TOTAL_DAILY_INSULIN_CHANGED);
    setIf(!isSameBasal(basal(), oldBasal), StatusChangedFlags::ACTIVE_BASAL_RATE_CHANGED);
    setIf(mPump.activeBolusId != oldBolusId, StatusChangedFlags::ACTIVE_BOLUS_CHANGED);
    setIf(mPump.nextHistorySequence != oldHistory, StatusChangedFlags::HISTORY_EVENT_RECORDED);

    // Tell the phone about every change, also when its flag was still set from the previous one.
    mStatusChangedFlags |= flags;
    uint8_t changed = (flags != 0U) ? STATUS_CHANGED : 0U;
    changed |= (newStatus == oldStatus) ? 0U : STATUS;
    changed |= annunciationChanged ? ANNUNCIATION : 0U;
    return changed;
}

uint8_t IdsReadModel::onTherapySnapshot(const PumpTherapySnapshot &snapshot)
{
    if (snapshot.snapshotSequence != 0U && snapshot.snapshotSequence < mLastSnapshotSequence)
    {
        return 0U;
    }
    return apply([this, &snapshot]() {
        mHasPumpState = true;
        if (snapshot.snapshotSequence != 0U)
        {
            mLastSnapshotSequence = snapshot.snapshotSequence;
        }
        mPump = snapshot;
        if (mPhoneBolus.bolusId != 0U && snapshot.lastBolusId == mPhoneBolus.bolusId)
        {
            mPhoneBolus = {}; // The active bolus or the totals include it now
        }
    });
}

void IdsReadModel::expectBolus(uint16_t requestNumber)
{
    mPhoneBolus = PhoneBolus{requestNumber, 0U, true};
}

void IdsReadModel::onBolusAnswer(const RequestAnswer &answer)
{
    if (!mPhoneBolus.isUnaccounted || answer.kind != RequestKind::BOLUS ||
        answer.request.source != RequestSource::PHONE || answer.request.number != mPhoneBolus.requestNumber)
    {
        return;
    }
    if (answer.accepted)
    {
        mPhoneBolus.bolusId = answer.bolusId;
    }
    else
    {
        mPhoneBolus = {};
    }
}

std::optional<AnnunciationType> IdsReadModel::findAnnunciation(uint16_t instanceId) const
{
    const ActiveAnnunciations &annunciations = mPump.annunciations;
    for (uint8_t i = 0U; i < annunciations.activeAnnunciationCount; ++i)
    {
        const auto id = static_cast<uint16_t>(mFirstAnnunciationId + annunciations.annunciationSequence[i]);
        if (id == instanceId && !annunciations.annunciationAcknowledged[i])
        {
            return annunciations.activeAnnunciations[i];
        }
    }
    return std::nullopt;
}

void IdsReadModel::onBolusProgress(const BolusProgressUpdate &update)
{
    if (update.bolusId != 0U)
    {
        mProgressBolusId = update.bolusId;
        mBolusDeliveredUnits = update.deliveredAmount;
    }
}

void IdsReadModel::setFirstAnnunciationId(uint16_t firstId)
{
    mFirstAnnunciationId = firstId;
}

uint16_t IdsReadModel::annunciationIdsUsed() const
{
    return mPump.annunciations.nextAnnunciationSequence;
}

TherapyControlState IdsReadModel::therapyState() const
{
    if (!mHasPumpState)
    {
        return TherapyControlState::UNDETERMINED;
    }
    // Stop, not Pause: a paused pump delivers the missed insulin afterwards (IDS 4.2.1.1).
    return mPump.deliveryReady ? mPump.therapyControlState : TherapyControlState::STOP;
}

IdsPacket IdsReadModel::status() const
{
    const bool levelKnown = mPump.reservoirAttached && mPump.reservoirLevelKnown;
    IdsPacket packet{};
    packet.add8(static_cast<uint8_t>(therapyState()));
    packet.add8(static_cast<uint8_t>(mPump.operationalState));
    packet.add16(levelKnown ? SFloat(mPump.reservoirLevelUnits).value() : SFLOAT_NAN);
    packet.add8(mPump.reservoirAttached ? RESERVOIR_ATTACHED : 0U);
    return packet;
}

IdsPacket IdsReadModel::statusChanged() const
{
    IdsPacket packet{};
    packet.add16(mStatusChangedFlags);
    return packet;
}

IdsPacket IdsReadModel::annunciation() const
{
    IdsPacket packet{};
    const ActiveAnnunciations &annunciations = mPump.annunciations;
    const auto firstPending = annunciations.highestUnacknowledgedIndex(true);
    const auto index = firstPending.has_value() ? firstPending : annunciations.highestUnacknowledgedIndex(false);
    if (!index.has_value())
    {
        packet.add8(0U);
        return packet;
    }
    packet.add8(ANNUNCIATION_PRESENT);
    packet.add16(static_cast<uint16_t>(mFirstAnnunciationId + annunciations.annunciationSequence[*index]));
    packet.add16(static_cast<uint16_t>(annunciations.activeAnnunciations[*index]));
    packet.add8(
        static_cast<uint8_t>(firstPending.has_value() ? AnnunciationStatus::PENDING : AnnunciationStatus::SNOOZED));
    return packet;
}

IdsPacket IdsReadModel::features()
{
    constexpr uint32_t FLAGS = static_cast<uint32_t>(IddFeatureFlags::BASAL_RATE) |
                               static_cast<uint32_t>(IddFeatureFlags::TBR_ABSOLUTE) |
                               static_cast<uint32_t>(IddFeatureFlags::FAST_BOLUS) |
                               static_cast<uint32_t>(IddFeatureFlags::BOLUS_ACTIVATION_TYPE);
    return featuresWithFlags(FLAGS);
}

IdsPacket IdsReadModel::featuresWithFlags(uint32_t flags)
{
    IdsPacket packet{};
    packet.add16(0xFFFF); // No E2E-Protection: fixed CRC and counter (IDS 3.5.1.1).
    packet.add8(0U);
    packet.add16(SFloat(INSULIN_CONCENTRATION).value());
    packet.add16(static_cast<uint16_t>(flags & 0xFFFFU));
    packet.add8(static_cast<uint8_t>((flags >> 16U) & 0xFFU));
    return packet;
}

IdsPacket IdsReadModel::handleStatusReader(const uint8_t *request, size_t length, time_t now)
{
    if (request == nullptr || length < OP_CODE_LENGTH)
    {
        return {};
    }
    const uint16_t opCode = sys_get_le16(request);
    const size_t operandLength = length - OP_CODE_LENGTH;
    if (mPhoneBolus.isUnaccounted && dependsOnBolus(static_cast<StatusReaderOpCode>(opCode)))
    {
        // The phone would conclude that the bolus was not given, and send it again
        return responseCode(opCode, StatusReaderResponse::PROCEDURE_NOT_COMPLETED);
    }
    switch (static_cast<StatusReaderOpCode>(opCode))
    {
    case StatusReaderOpCode::RESET_STATUS: {
        const uint16_t flags = (operandLength == sizeof(uint16_t)) ? sys_get_le16(&request[OP_CODE_LENGTH]) : 0U;
        if (operandLength != sizeof(uint16_t) || (flags & ~VALID_STATUS_FLAGS) != 0U)
        {
            return responseCode(opCode, StatusReaderResponse::INVALID_OPERAND);
        }
        mStatusChangedFlags &= static_cast<uint16_t>(~flags);
        return responseCode(opCode, StatusReaderResponse::SUCCESS);
    }
    case StatusReaderOpCode::GET_ACTIVE_BOLUS_IDS:
        return (operandLength == 0U) ? activeBolusIds() : responseCode(opCode, StatusReaderResponse::INVALID_OPERAND);
    case StatusReaderOpCode::GET_ACTIVE_BOLUS_DELIVERY:
        if (operandLength != sizeof(uint16_t) + sizeof(uint8_t))
        {
            return responseCode(opCode, StatusReaderResponse::INVALID_OPERAND);
        }
        return activeBolusDelivery(sys_get_le16(&request[OP_CODE_LENGTH]),
                                   static_cast<BolusValueSelection>(request[OP_CODE_LENGTH + sizeof(uint16_t)]));
    case StatusReaderOpCode::GET_ACTIVE_BASAL_RATE:
        return (operandLength == 0U) ? activeBasalRate(now)
                                     : responseCode(opCode, StatusReaderResponse::INVALID_OPERAND);
    case StatusReaderOpCode::GET_TOTAL_DAILY_INSULIN:
        return (operandLength == 0U) ? totalDailyInsulin()
                                     : responseCode(opCode, StatusReaderResponse::INVALID_OPERAND);
    case StatusReaderOpCode::GET_DELIVERED_INSULIN:
        return (operandLength == 0U) ? deliveredInsulin() : responseCode(opCode, StatusReaderResponse::INVALID_OPERAND);
    default:
        return responseCode(opCode, StatusReaderResponse::OP_CODE_NOT_SUPPORTED);
    }
}

IdsPacket IdsReadModel::activeBolusIds() const
{
    if (!mHasPumpState)
    {
        return responseCode(static_cast<uint16_t>(StatusReaderOpCode::GET_ACTIVE_BOLUS_IDS),
                            StatusReaderResponse::PROCEDURE_NOT_COMPLETED);
    }
    const uint16_t bolusId = mPump.activeBolusId; // The pump gives one bolus at a time
    IdsPacket packet{};
    packet.add16(static_cast<uint16_t>(StatusReaderOpCode::GET_ACTIVE_BOLUS_IDS_RESPONSE));
    packet.add8((bolusId != 0U) ? 1U : 0U);
    if (bolusId != 0U)
    {
        packet.add16(bolusId);
    }
    return packet;
}

IdsPacket IdsReadModel::activeBolusDelivery(uint16_t bolusId, BolusValueSelection selection) const
{
    constexpr auto OP_CODE = static_cast<uint16_t>(StatusReaderOpCode::GET_ACTIVE_BOLUS_DELIVERY);
    const float delivered = (mProgressBolusId == bolusId) ? mBolusDeliveredUnits : 0.0f;
    float units = 0.0f;
    switch (selection)
    {
    case BolusValueSelection::PROGRAMMED:
        units = mPump.activeBolus.units;
        break;
    case BolusValueSelection::REMAINING:
        units = std::max(0.0f, mPump.activeBolus.units - delivered);
        break;
    case BolusValueSelection::DELIVERED:
        units = delivered;
        break;
    default:
        return responseCode(OP_CODE, StatusReaderResponse::INVALID_OPERAND);
    }
    if (bolusId == 0U || bolusId != mPump.activeBolusId)
    {
        return responseCode(OP_CODE, StatusReaderResponse::PROCEDURE_NOT_APPLICABLE);
    }

    IdsPacket packet{};
    packet.add16(static_cast<uint16_t>(StatusReaderOpCode::GET_ACTIVE_BOLUS_DELIVERY_RESPONSE));
    packet.add8(BOLUS_ACTIVATION_TYPE_PRESENT);
    packet.add16(bolusId);
    packet.add8(static_cast<uint8_t>(BolusType::FAST));
    packet.add16(SFloat(units).value());
    packet.add16(0U); // Extended amount
    packet.add16(0U); // Duration
    packet.add8(static_cast<uint8_t>(mPump.activeBolus.activationType));
    return packet;
}

IdsPacket IdsReadModel::totalDailyInsulin() const
{
    if (!mHasPumpState || !mPump.todayValid)
    {
        // An error is safer than a total that is too low
        return responseCode(static_cast<uint16_t>(StatusReaderOpCode::GET_TOTAL_DAILY_INSULIN),
                            StatusReaderResponse::PROCEDURE_NOT_COMPLETED);
    }
    const InsulinTotals &today = mPump.today;
    IdsPacket packet{};
    packet.add16(static_cast<uint16_t>(StatusReaderOpCode::GET_TOTAL_DAILY_INSULIN_RESPONSE));
    packet.add16(SFloat(today.bolusUnits).value());
    packet.add16(SFloat(today.basalUnits).value());
    packet.add16(SFloat(today.bolusUnits + today.basalUnits).value());
    return packet;
}

IdsPacket IdsReadModel::deliveredInsulin() const
{
    if (!mHasPumpState || !mPump.deliveredValid)
    {
        return responseCode(static_cast<uint16_t>(StatusReaderOpCode::GET_DELIVERED_INSULIN),
                            StatusReaderResponse::PROCEDURE_NOT_COMPLETED);
    }
    const InsulinTotals &delivered = mPump.delivered;
    IdsPacket packet{};
    packet.add16(static_cast<uint16_t>(StatusReaderOpCode::GET_DELIVERED_INSULIN_RESPONSE));
    packet.add32(encodeDelivered(delivered.bolusUnits));
    packet.add32(encodeDelivered(delivered.basalUnits));
    return packet;
}

IdsPacket IdsReadModel::activeBasalRate(time_t now) const
{
    if (therapyState() != TherapyControlState::RUN || mPump.activeBasalTemplate == 0U)
    {
        return responseCode(static_cast<uint16_t>(StatusReaderOpCode::GET_ACTIVE_BASAL_RATE),
                            StatusReaderResponse::PROCEDURE_NOT_APPLICABLE);
    }
    const TempBasalRate &tbr = mPump.activeTbr;
    const bool tbrRunning = tbr.active && tbr.endTimestamp > now;

    IdsPacket packet{};
    packet.add16(static_cast<uint16_t>(StatusReaderOpCode::GET_ACTIVE_BASAL_RATE_RESPONSE));
    packet.add8(tbrRunning ? TBR_PRESENT : 0U);
    packet.add8(mPump.activeBasalTemplate);
    packet.add16(SFloat(mPump.scheduledBasalRateUph).value());
    if (tbrRunning)
    {
        packet.add8(static_cast<uint8_t>(TbrType::ABSOLUTE));
        packet.add16(SFloat(mPump.effectiveBasalRateUph).value()); // After the safety limits.
        packet.add16(minutesRoundedUp(tbr.endTimestamp - tbr.startTimestamp));
        packet.add16(minutesRoundedUp(tbr.endTimestamp - now));
    }
    return packet;
}
