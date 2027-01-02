#include "IdsHistoryCodec.h"

#include <cmath>
#include <ctime>
#include <utils/sfloat.h>

namespace
{
    constexpr uint8_t UTC_ZONE = 0U; // With STANDARD_TIME: the time is exactly UTC
    constexpr uint8_t STANDARD_TIME = 0U;
    constexpr int TM_YEAR_BASE = 1900;
    constexpr time_t SECONDS_PER_DAY = 86400;
    constexpr uint8_t PROGRAMMED_HAS_ACTIVATION_TYPE = BIT(2);
    constexpr uint8_t DELIVERED_HAS_ACTIVATION_TYPE = BIT(0);
    constexpr uint8_t DELIVERED_HAS_END_REASON = BIT(1);
    constexpr uint8_t DAILY_TOTAL_DATE_TIME_CHANGED_WARNING = BIT(0);

    class Encoder
    {
    public:
        explicit Encoder(const LedgerLogEntry &entry) : mEntry(entry) {}

        IdsPacket &add(HistoryEventType type)
        {
            IdsPacket &packet = mRecords.packets[mRecords.count];
            packet.add16(static_cast<uint16_t>(type));
            packet.add32(mEntry.sequence + static_cast<uint32_t>(mRecords.count));
            packet.add16(0U); // Seconds since the Reference Time record of this entry
            ++mRecords.count;
            return packet;
        }

        void addDate(IdsPacket &packet, time_t time)
        {
            struct tm parts{};
            const bool isKnown = time > 0 && gmtime_r(&time, &parts) != nullptr;
            packet.add16(isKnown ? static_cast<uint16_t>(parts.tm_year + TM_YEAR_BASE) : 0U); // 0 = unknown
            packet.add8(isKnown ? static_cast<uint8_t>(parts.tm_mon + 1) : 0U);
            packet.add8(isKnown ? static_cast<uint8_t>(parts.tm_mday) : 0U);
        }

        void addReferenceTime()
        {
            const time_t time = static_cast<time_t>(mEntry.timestamp);
            RecordingReason reason = RecordingReason::PERIODIC;
            if (time <= 0)
            {
                reason = RecordingReason::DATE_TIME_LOSS;
            }
            else if (mEntry.type == LedgerEventType::REFERENCE_TIME)
            {
                reason = RecordingReason::SET_DATE_TIME;
            }
            const auto secondOfDay = static_cast<uint32_t>((time > 0) ? time % SECONDS_PER_DAY : 0);
            IdsPacket &packet = add(HistoryEventType::REFERENCE_TIME);
            packet.add8(static_cast<uint8_t>(reason));
            addDate(packet, time);
            packet.add8(static_cast<uint8_t>(secondOfDay / 3600U));
            packet.add8(static_cast<uint8_t>(secondOfDay / 60U % 60U));
            packet.add8(static_cast<uint8_t>(secondOfDay % 60U));
            packet.add8(UTC_ZONE);
            packet.add8(STANDARD_TIME);
        }

        void addBolus(HistoryEventType type, uint16_t bolusId)
        {
            IdsPacket &packet = add(type);
            packet.add16(bolusId);
            packet.add8(static_cast<uint8_t>(BolusType::FAST));
            packet.add16(SFloat(mEntry.units).value());
            packet.add16(SFloat(0.0f).value()); // No extended bolus
            packet.add16(0U);
        }

        void addBolusProgrammed()
        {
            addReferenceTime();
            addBolus(HistoryEventType::BOLUS_PROGRAMMED_1, mEntry.code);
            IdsPacket &packet = add(HistoryEventType::BOLUS_PROGRAMMED_2);
            packet.add8(PROGRAMMED_HAS_ACTIVATION_TYPE);
            packet.add8(activationType());
        }

        void addBolusDelivered(uint16_t bolusId, DeliveryEndReason reason)
        {
            addReferenceTime();
            addBolus(HistoryEventType::BOLUS_DELIVERED_1, bolusId);
            IdsPacket &packet = add(HistoryEventType::BOLUS_DELIVERED_2);
            packet.add8(DELIVERED_HAS_ACTIVATION_TYPE | DELIVERED_HAS_END_REASON);
            packet.add32(0U); // A bolus starts when it is programmed
            packet.add8(activationType());
            packet.add8(static_cast<uint8_t>(reason));
        }

        void addBasalRateChanged(float oldRate, float newRate)
        {
            IdsPacket &packet = add(HistoryEventType::BASAL_RATE_CHANGED);
            packet.add8(0U);
            packet.add16(SFloat(oldRate).value());
            packet.add16(SFloat(newRate).value());
        }

        void addBasalProfileBlockChanged()
        {
            const uint16_t blockNumber = history_detail::low(mEntry.detail);
            if (blockNumber <= 1U)
            {
                addReferenceTime();
            }
            IdsPacket &packet = add(HistoryEventType::BASAL_PROFILE_TIME_BLOCK_CHANGED);
            packet.add8(static_cast<uint8_t>(history_detail::high(mEntry.detail)));
            packet.add8(static_cast<uint8_t>(blockNumber));
            packet.add16(mEntry.code);
            packet.add16(SFloat(mEntry.units).value());
        }

        void addProfileTemplateActivated()
        {
            IdsPacket &packet = add(HistoryEventType::PROFILE_TEMPLATE_ACTIVATED);
            packet.add8(static_cast<uint8_t>(mEntry.code));
            packet.add8(static_cast<uint8_t>(history_detail::low(mEntry.detail)));
            packet.add8(static_cast<uint8_t>(history_detail::high(mEntry.detail)));
        }

        void addTbrSet(HistoryEventType type)
        {
            addReferenceTime();
            IdsPacket &packet = add(type);
            packet.add8(0U);
            packet.add8(static_cast<uint8_t>(TbrType::ABSOLUTE));
            packet.add16(SFloat(mEntry.units).value());
            packet.add16(mEntry.code);
            if (type == HistoryEventType::TBR_CHANGED)
            {
                packet.add16(history_detail::high(mEntry.detail));
            }
            addBasalRateChanged(rateInDetail(), mEntry.units);
        }

        void addTbrEnded()
        {
            DeliveryEndReason reason = DeliveryEndReason::COMPLETED;
            if (mEntry.code == TbrEndCode::ERROR_ABORT)
            {
                reason = DeliveryEndReason::ERROR_ABORT;
            }
            else if (mEntry.code != TbrEndCode::COMPLETED)
            {
                reason = DeliveryEndReason::CANCELED;
            }
            addReferenceTime();
            IdsPacket &packet = add(HistoryEventType::TBR_ENDED);
            packet.add8(0U);
            packet.add8(static_cast<uint8_t>(TbrType::ABSOLUTE));
            packet.add16(history_detail::high(mEntry.detail));
            packet.add8(static_cast<uint8_t>(reason));
            addBasalRateChanged(mEntry.units, rateInDetail());
        }

        void addAnnunciation()
        {
            const uint16_t state = history_detail::high(mEntry.detail);
            AnnunciationStatus status = AnnunciationStatus::PENDING;
            if (state == AnnunciationEventState::CONFIRMED)
            {
                status = AnnunciationStatus::CONFIRMED;
            }
            else if (state != AnnunciationEventState::PENDING)
            {
                return; // Omit internal audit entries and unsupported transitions
            }
            addReferenceTime();
            IdsPacket &part1 = add(HistoryEventType::ANNUNCIATION_STATUS_CHANGED_1);
            part1.add8(0U); // No AuxInfo1/2
            part1.add16(history_detail::low(mEntry.detail));
            part1.add16(mEntry.code);
            part1.add8(static_cast<uint8_t>(status));
            IdsPacket &part2 = add(HistoryEventType::ANNUNCIATION_STATUS_CHANGED_2);
            part2.add8(0U); // No AuxInfo3/4/5
        }

        void addPrimingDone()
        {
            PrimingEndReason reason = PrimingEndReason::PROGRAMMED_AMOUNT_REACHED;
            if (mEntry.code == 1U)
            {
                reason = PrimingEndReason::ABORTED_BY_USER;
            }
            else if (mEntry.code == 2U)
            {
                reason = PrimingEndReason::ERROR_ABORT;
            }
            addReferenceTime();
            IdsPacket &packet = add(HistoryEventType::PRIMING_DONE);
            packet.add8(0U); // No Annunciation Instance ID
            packet.add16(SFloat(mEntry.units).value());
            packet.add8(static_cast<uint8_t>(reason));
        }

        void addTherapyState()
        {
            const bool isStopped = mEntry.code == TherapyStateCode::STOPPED;
            addReferenceTime();
            IdsPacket &packet = add(HistoryEventType::THERAPY_CONTROL_STATE_CHANGED);
            packet.add8(static_cast<uint8_t>(isStopped ? TherapyControlState::RUN : TherapyControlState::STOP));
            packet.add8(static_cast<uint8_t>(isStopped ? TherapyControlState::STOP : TherapyControlState::RUN));
        }

        void addDailyTotal()
        {
            addReferenceTime();
            IdsPacket &packet = add(HistoryEventType::TOTAL_DAILY_INSULIN);
            const uint8_t flags = ((mEntry.detail & DailyTotalDetail::DATE_TIME_CHANGED_FLAG) != 0U)
                                      ? DAILY_TOTAL_DATE_TIME_CHANGED_WARNING
                                      : 0U;
            packet.add8(flags);
            packet.add16(SFloat(mEntry.units).value());
            packet.add16(SFloat(static_cast<float>(mEntry.detail & DailyTotalDetail::BASAL_MASK) / 1000.0f).value());
            addDate(packet, static_cast<time_t>(mEntry.code) * SECONDS_PER_DAY);
        }

        float rateInDetail() const
        {
            return static_cast<float>(history_detail::low(mEntry.detail)) / 1000.0f;
        }

        const ids_history_codec::Records &records() const
        {
            return mRecords;
        }

    private:
        uint8_t activationType() const
        {
            const auto type = static_cast<BolusActivationType>(history_detail::low(mEntry.detail));
            const bool isKnown = type == BolusActivationType::MANUAL || type == BolusActivationType::RECOMMENDED ||
                                 type == BolusActivationType::RECOMMENDED_CHANGED ||
                                 type == BolusActivationType::COMMANDED;
            return static_cast<uint8_t>(isKnown ? type : BolusActivationType::UNDETERMINED);
        }

        const LedgerLogEntry &mEntry;
        ids_history_codec::Records mRecords{};
    };
} // namespace

ids_history_codec::Records ids_history_codec::encode(const LedgerLogEntry &entry)
{
    Encoder encoder(entry);
    if (!std::isfinite(entry.units))
    {
        return encoder.records();
    }
    const uint16_t high = history_detail::high(entry.detail);
    switch (entry.type)
    {
    case LedgerEventType::REFERENCE_TIME:
        encoder.addReferenceTime();
        break;
    case LedgerEventType::BOLUS_PROGRAMMED:
        encoder.addBolusProgrammed();
        break;
    case LedgerEventType::BOLUS_DELIVERED:
        encoder.addBolusDelivered(entry.code, DeliveryEndReason::COMPLETED);
        break;
    case LedgerEventType::BOLUS_ABORTED:
        encoder.addBolusDelivered(entry.code,
                                  (high != 0U) ? DeliveryEndReason::ERROR_ABORT : DeliveryEndReason::CANCELED);
        break;
    case LedgerEventType::BROWNOUT_RECONCILED:
        if (high != 0U) // 0 = basal, which is only in the totals
        {
            encoder.addBolusDelivered(high, DeliveryEndReason::ERROR_ABORT);
        }
        break;
    case LedgerEventType::BASAL_RATE_CHANGED:
        encoder.addReferenceTime();
        encoder.addBasalRateChanged(encoder.rateInDetail(), entry.units);
        break;
    case LedgerEventType::BASAL_PROFILE_BLOCK_CHANGED:
        encoder.addBasalProfileBlockChanged();
        break;
    case LedgerEventType::BASAL_TEMPLATE_ACTIVATED:
        encoder.addReferenceTime();
        encoder.addProfileTemplateActivated();
        break;
    case LedgerEventType::TBR_STARTED:
        encoder.addTbrSet(HistoryEventType::TBR_STARTED);
        break;
    case LedgerEventType::TBR_CHANGED:
        encoder.addTbrSet(HistoryEventType::TBR_CHANGED);
        break;
    case LedgerEventType::TBR_ENDED:
        encoder.addTbrEnded();
        break;
    case LedgerEventType::THERAPY_STATE_CHANGED:
        encoder.addTherapyState();
        break;
    case LedgerEventType::DAILY_TOTAL:
        if (entry.code >= DailyTotalDetail::FIRST_DAY) // Test pumps with older firmware stored something else here
        {
            encoder.addDailyTotal();
        }
        break;
    case LedgerEventType::ALARM:
    case LedgerEventType::FAULT:
        if (entry.code != 0U)
        {
            encoder.addAnnunciation();
        }
        break;
    case LedgerEventType::PRIME:
        encoder.addPrimingDone();
        break;
    default:
        break; // Retract and missed basal have no standard IDS history event
    }
    return encoder.records();
}
