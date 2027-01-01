#include "HistoryExport.h"

#include <algorithm>
#include <cmath>
#include <gtest/gtest.h>
#include <utils/sfloat.h>
#include <vector>

namespace
{
    using Bytes = std::vector<uint8_t>;
    using Action = HistoryExport::Action;
    constexpr int64_t TIME = 1798968615; // 2027-01-03 09:30:15 UTC
    constexpr uint32_t SEQUENCE = 5U;
    const Bytes DATE = {0xEB, 0x07, 1, 3, 9, 30, 15, 0, 0}; // The last two: UTC, standard time

    Bytes bytes(const IdsPacket &packet)
    {
        return Bytes(packet.data.begin(), packet.data.begin() + packet.length);
    }

    Bytes operator+(Bytes a, const Bytes &b)
    {
        a.insert(a.end(), b.begin(), b.end());
        return a;
    }

    Bytes units(float value)
    {
        const uint16_t raw = SFloat(value).value();
        return {static_cast<uint8_t>(raw & 0xFFU), static_cast<uint8_t>(raw >> 8U)};
    }

    /// Type, number and offset of record `index` of the entry.
    Bytes header(uint16_t type, uint8_t index)
    {
        const auto number = static_cast<uint8_t>(SEQUENCE + index);
        return {static_cast<uint8_t>(type & 0xFFU), static_cast<uint8_t>(type >> 8U), number, 0, 0, 0, 0, 0};
    }

    Bytes referenceTime(uint8_t reason = 0x3C)
    {
        return header(0x000F, 0) + Bytes{reason} + DATE;
    }

    std::vector<Bytes> encode(LedgerEventType type, float amount, uint16_t code, uint32_t detail, int64_t time = TIME)
    {
        LedgerLogEntry entry{};
        entry.sequence = SEQUENCE;
        entry.detail = detail;
        entry.timestamp = time;
        entry.units = amount;
        entry.code = code;
        entry.type = type;
        const ids_history_codec::Records records = ids_history_codec::encode(entry);
        std::vector<Bytes> all{};
        for (size_t i = 0U; i < records.count; ++i)
        {
            all.push_back(bytes(records.packets[i]));
        }
        return all;
    }

    std::vector<Bytes> bolusDelivered(uint8_t activationType, uint8_t reason)
    {
        return {referenceTime(), header(0x0069, 1) + Bytes{0x34, 0x12, 0x33} + units(1.5f) + units(0.0f) + Bytes{0, 0},
                header(0x0096, 2) + Bytes{0x03, 0, 0, 0, 0, activationType, reason}};
    }

    using Records = std::vector<Bytes>;
} // namespace

TEST(IdsHistoryCodecTest, referenceTime_Should_SayWhyItWasRecorded)
{
    EXPECT_EQ(encode(LedgerEventType::REFERENCE_TIME, 0.0f, 0U, 0U), Records{referenceTime(0x33)});
    EXPECT_EQ(encode(LedgerEventType::REFERENCE_TIME, 0.0f, 0U, 0U, 0),
              (Records{header(0x000F, 0) + Bytes{0x55, 0, 0, 0, 0, 0, 0, 0, 0, 0}}));
}

TEST(IdsHistoryCodecTest, bolus_Should_HaveItsIdAmountAndSource)
{
    EXPECT_EQ(
        encode(LedgerEventType::BOLUS_PROGRAMMED, 1.5f, 0x1234, 0x5A),
        (Records{referenceTime(), header(0x005A, 1) + Bytes{0x34, 0x12, 0x33} + units(1.5f) + units(0.0f) + Bytes{0, 0},
                 header(0x0066, 2) + Bytes{0x04, 0x5A}}));
    EXPECT_EQ(encode(LedgerEventType::BOLUS_DELIVERED, 1.5f, 0x1234, 0x33), bolusDelivered(0x33, 0x33));
    EXPECT_EQ(encode(LedgerEventType::BOLUS_ABORTED, 1.5f, 0x1234, 0x33), bolusDelivered(0x33, 0x3C));
    EXPECT_EQ(encode(LedgerEventType::BOLUS_ABORTED, 1.5f, 0x1234, 0x10033), bolusDelivered(0x33, 0x55));
}

TEST(IdsHistoryCodecTest, interruptedBolus_Should_BeAnError_And_InterruptedBasalNothing)
{
    // 0x07 is no activation type, such as from a pump with older firmware
    EXPECT_EQ(encode(LedgerEventType::BROWNOUT_RECONCILED, 1.5f, 1U, 0x12340007U), bolusDelivered(0x0F, 0x55));
    EXPECT_TRUE(encode(LedgerEventType::BROWNOUT_RECONCILED, 0.05f, 0U, 0x0FU).empty());
}

TEST(IdsHistoryCodecTest, tempBasal_Should_IncludeTheChangeOfTheBasalRate)
{
    EXPECT_EQ(encode(LedgerEventType::TBR_STARTED, 0.5f, 30U, 1200U),
              (Records{referenceTime(), header(0x00A5, 1) + Bytes{0, 0x33} + units(0.5f) + Bytes{30, 0},
                       header(0x0099, 2) + Bytes{0} + units(1.2f) + units(0.5f)}));
    EXPECT_EQ(encode(LedgerEventType::TBR_CHANGED, 0.5f, 30U, history_detail::pack(1200U, 7U)),
              (Records{referenceTime(), header(0x00C3, 1) + Bytes{0, 0x33} + units(0.5f) + Bytes{30, 0, 7, 0},
                       header(0x0099, 2) + Bytes{0} + units(1.2f) + units(0.5f)}));
    for (const uint8_t canceled : {0U, 1U})
    {
        const uint8_t reason = (canceled != 0U) ? 0x3CU : 0x33U;
        EXPECT_EQ(encode(LedgerEventType::TBR_ENDED, 0.5f, canceled, history_detail::pack(1200U, 7U)),
                  (Records{referenceTime(), header(0x00AA, 1) + Bytes{0, 0x33, 7, 0, reason},
                           header(0x0099, 2) + Bytes{0} + units(0.5f) + units(1.2f)}));
    }
}

TEST(IdsHistoryCodecTest, otherEvents_Should_FollowTheStandard)
{
    EXPECT_EQ(encode(LedgerEventType::BASAL_RATE_CHANGED, 0.8f, 0U, 1200U),
              (Records{referenceTime(), header(0x0099, 1) + Bytes{0} + units(1.2f) + units(0.8f)}));
    EXPECT_EQ(encode(LedgerEventType::DAILY_TOTAL, 12.5f, 20820U, 20000U), // 2027-01-02
              (Records{referenceTime(),
                       header(0x00FF, 1) + Bytes{0} + units(12.5f) + units(20.0f) + Bytes{0xEB, 0x07, 1, 2}}));
    EXPECT_EQ(encode(LedgerEventType::DAILY_TOTAL, 12.5f, 20820U, 20000U | DailyTotalDetail::DATE_TIME_CHANGED_FLAG),
              (Records{referenceTime(),
                       header(0x00FF, 1) + Bytes{1} + units(12.5f) + units(20.0f) + Bytes{0xEB, 0x07, 1, 2}}));
    EXPECT_EQ(encode(LedgerEventType::BASAL_PROFILE_BLOCK_CHANGED, 0.8f, 1440U, history_detail::pack(1U, 1U)),
              (Records{referenceTime(), header(0x00F0, 1) + Bytes{1, 1, 0xA0, 0x05} + units(0.8f)}));
    EXPECT_EQ(encode(LedgerEventType::BASAL_PROFILE_BLOCK_CHANGED, 1.1f, 720U, history_detail::pack(2U, 1U)),
              (Records{header(0x00F0, 0) + Bytes{1, 2, 0xD0, 0x02} + units(1.1f)}));
    EXPECT_EQ(encode(LedgerEventType::BASAL_TEMPLATE_ACTIVATED, 0.0f, 0x33U, history_detail::pack(1U, 3U)),
              (Records{referenceTime(), header(0x00CC, 1) + Bytes{0x33, 1, 3}}));
    EXPECT_EQ(encode(LedgerEventType::THERAPY_STATE_CHANGED, 0.0f, TherapyStateCode::STOPPED, 0U),
              (Records{referenceTime(), header(0x0303, 1) + Bytes{0x55, 0x33}}));
    EXPECT_EQ(encode(LedgerEventType::THERAPY_STATE_CHANGED, 0.0f, TherapyStateCode::RESUMED, 0U),
              (Records{referenceTime(), header(0x0303, 1) + Bytes{0x33, 0x55}}));
}

TEST(IdsHistoryCodecTest, entries_Should_BeLeftOut_When_IdsHasNoEventForThem)
{
    EXPECT_TRUE(encode(LedgerEventType::BASAL_MISSED, 0.05f, 1U, 0U).empty());
    EXPECT_TRUE(encode(LedgerEventType::DAILY_TOTAL, 12.5f, 1U, 0U).empty()); // From older firmware
    EXPECT_TRUE(encode(static_cast<LedgerEventType>(200), 1.0f, 1U, 0U).empty());
    EXPECT_TRUE(encode(LedgerEventType::BOLUS_DELIVERED, NAN, 1U, 0U).empty());
}

TEST(IdsHistoryCodecTest, alarmFaultAndPrime_Should_EncodeStandardIdsEvents)
{
    EXPECT_EQ(
        encode(LedgerEventType::ALARM, 0.0f, static_cast<uint16_t>(AnnunciationType::OCCLUSION_DETECTED),
               history_detail::pack(7U, AnnunciationEventState::PENDING)),
        (Records{referenceTime(), header(0x033F, 1) + Bytes{0, 7, 0, 0x3C, 0x00, 0x33}, header(0x0356, 2) + Bytes{0}}));
    EXPECT_EQ(
        encode(LedgerEventType::FAULT, 0.0f, static_cast<uint16_t>(AnnunciationType::OCCLUSION_DETECTED),
               history_detail::pack(7U, AnnunciationEventState::CONFIRMED)),
        (Records{referenceTime(), header(0x033F, 1) + Bytes{0, 7, 0, 0x3C, 0x00, 0x55}, header(0x0356, 2) + Bytes{0}}));
    EXPECT_TRUE(encode(LedgerEventType::FAULT, 0.0f, static_cast<uint16_t>(AnnunciationType::SYSTEM_ISSUE),
                       history_detail::pack(0U, AnnunciationEventState::AUDIT))
                    .empty());
    EXPECT_TRUE(encode(LedgerEventType::FAULT, 0.0f, static_cast<uint16_t>(AnnunciationType::SYSTEM_ISSUE),
                       history_detail::pack(0U, 99U))
                    .empty());
    EXPECT_EQ(encode(LedgerEventType::PRIME, 1.2f, 0U, 0U),
              (Records{referenceTime(), header(0x039A, 1) + Bytes{0} + units(1.2f) + Bytes{0x3C}}));
}

TEST(IdsHistoryCodecTest, tbrEndedByRestart_Should_EncodeErrorAbort)
{
    EXPECT_EQ(encode(LedgerEventType::TBR_ENDED, 0.5f, TbrEndCode::ERROR_ABORT, history_detail::pack(1200U, 0U)),
              (Records{referenceTime(), header(0x00AA, 1) + Bytes{0, 0x33, 0, 0, 0x55},
                       header(0x0099, 2) + Bytes{0} + units(0.5f) + units(1.2f)}));
}

TEST(IdsHistoryCodecTest, idsRecordCount_Should_MatchEncodedRecordCountForAllTypes)
{
    const auto check = [](LedgerEventType type, float unitsValue, uint16_t code, uint32_t detail) {
        LedgerLogEntry entry{};
        entry.sequence = SEQUENCE;
        entry.type = type;
        entry.units = unitsValue;
        entry.code = code;
        entry.detail = detail;
        entry.timestamp = TIME;
        EXPECT_EQ(idsRecordCount(entry), ids_history_codec::encode(entry).count)
            << "type=" << static_cast<unsigned>(type) << " code=" << code << " detail=" << detail;
    };

    check(LedgerEventType::REFERENCE_TIME, 0.0f, 0U, 0U);
    check(LedgerEventType::BOLUS_PROGRAMMED, 1.5f, 1U, 0x33U);
    check(LedgerEventType::BOLUS_DELIVERED, 1.5f, 1U, 0x33U);
    check(LedgerEventType::BOLUS_DELIVERED, NAN, 1U, 0x33U);
    check(LedgerEventType::BOLUS_ABORTED, 1.5f, 1U, 0x33U);
    check(LedgerEventType::BROWNOUT_RECONCILED, 1.5f, 1U, history_detail::pack(0x0FU, 1U));
    check(LedgerEventType::BROWNOUT_RECONCILED, 0.1f, 0U, history_detail::pack(0x0FU, 0U));
    check(LedgerEventType::BASAL_RATE_CHANGED, 0.8f, 0U, 1000U);
    check(LedgerEventType::BASAL_PROFILE_BLOCK_CHANGED, 0.8f, 1440U, history_detail::pack(1U, 1U));
    check(LedgerEventType::BASAL_PROFILE_BLOCK_CHANGED, 1.1f, 720U, history_detail::pack(2U, 1U));
    check(LedgerEventType::BASAL_TEMPLATE_ACTIVATED, 0.0f, 0x33U, history_detail::pack(1U, 3U));
    check(LedgerEventType::TBR_STARTED, 0.5f, 30U, 1000U);
    check(LedgerEventType::TBR_CHANGED, 0.5f, 30U, history_detail::pack(1000U, 5U));
    check(LedgerEventType::TBR_ENDED, 0.5f, 0U, history_detail::pack(1000U, 5U));
    check(LedgerEventType::THERAPY_STATE_CHANGED, 0.0f, TherapyStateCode::STOPPED, 0U);
    check(LedgerEventType::DAILY_TOTAL, 10.0f, DailyTotalDetail::FIRST_DAY, 1000U);
    check(LedgerEventType::DAILY_TOTAL, 10.0f, 1U, 1000U);
    check(LedgerEventType::ALARM, 0.0f, static_cast<uint16_t>(AnnunciationType::OCCLUSION_DETECTED),
          history_detail::pack(1U, AnnunciationEventState::PENDING));
    check(LedgerEventType::FAULT, 0.0f, static_cast<uint16_t>(AnnunciationType::OCCLUSION_DETECTED),
          history_detail::pack(1U, AnnunciationEventState::CONFIRMED));
    check(LedgerEventType::FAULT, 0.0f, static_cast<uint16_t>(AnnunciationType::SYSTEM_ISSUE),
          history_detail::pack(0U, AnnunciationEventState::AUDIT));
    check(LedgerEventType::FAULT, 0.0f, 0U, history_detail::pack(0U, AnnunciationEventState::PENDING));
    check(LedgerEventType::PRIME, 1.0f, 0U, 0U);
    check(LedgerEventType::BASAL_DELIVERED, 0.1f, 0U, 0U);
    check(LedgerEventType::RETRACT, 0.0f, 0U, 0U);
    check(LedgerEventType::BASAL_MISSED, 0.05f, 1U, 0U);
}

class HistoryExportTest : public ::testing::Test
{
protected:
    /// Exported entries from `mOldest` on: each `BOLUS_PROGRAMMED` consumes 3 consecutive IDS sequence numbers.
    HistoryPage read(uint32_t first)
    {
        HistoryPage page{first, mReadable};
        uint32_t seq = 1U;
        for (uint32_t i = 0U; mReadable && i < mEnd && page.count < page.entries.size(); ++i)
        {
            const bool isExported = (i % 2U == 0U);
            const uint32_t count = isExported ? 3U : 0U;
            if (i >= mOldest && isExported && seq + count > first)
            {
                LedgerLogEntry &entry = page.entries[page.count++];
                entry.sequence = seq;
                entry.timestamp = TIME;
                entry.type = LedgerEventType::BOLUS_PROGRAMMED;
            }
            seq += count;
        }
        return page;
    }

    /// Run a request until its response.
    Bytes run(const Bytes &request)
    {
        mNumbers.clear();
        mExport.start(request.data(), request.size());
        for (int i = 0; i < 10000; ++i)
        {
            const HistoryExport::Step step = mExport.next();
            if (step.action == Action::RESPOND)
            {
                EXPECT_FALSE(mExport.isRunning());
                return bytes(step.packet);
            }
            if (step.action == Action::REQUEST_PAGE)
            {
                mExport.onPage(read(step.firstSequence));
            }
            if (step.action == Action::SEND_RECORD)
            {
                mNumbers.push_back(step.packet.data[2] + step.packet.data[3] * 256U);
                mExport.recordSent();
            }
        }
        ADD_FAILURE() << "No response";
        return {};
    }

    static Bytes from(uint8_t opCode, uint32_t number)
    {
        return {opCode,
                0x55,
                0x0F,
                static_cast<uint8_t>(number),
                static_cast<uint8_t>(number >> 8U),
                static_cast<uint8_t>(number >> 16U),
                static_cast<uint8_t>(number >> 24U)};
    }

    HistoryExport mExport;
    std::vector<uint32_t> mNumbers;
    uint32_t mOldest{0U};
    uint32_t mEnd{40U}; // More than two pages
    bool mReadable{true};
};

TEST_F(HistoryExportTest, all_Should_BeInOrderAndComplete_And_MatchTheCount)
{
    for (const uint32_t end : {1U, 15U, 16U, 17U, 32U, 33U, 40U})
    {
        mEnd = end;
        std::vector<uint32_t> expected{};
        uint32_t seq = 1U;
        for (uint32_t i = 0U; i < end; i += 2U)
        {
            expected.insert(expected.end(), {seq, seq + 1U, seq + 2U});
            seq += 3U;
        }
        EXPECT_EQ(run({0x33, 0x33, 0x0F}), (Bytes{0x0F, 0x0F, 0x33, 0xF0})) << end;
        EXPECT_EQ(mNumbers, expected) << end;
        EXPECT_EQ(run({0x5A, 0x33, 0x0F}), (Bytes{0x66, 0x0F, static_cast<uint8_t>(expected.size()), 0, 0, 0})) << end;
        EXPECT_TRUE(mNumbers.empty());
    }
}

TEST_F(HistoryExportTest, sync_Should_StartAtTheRequestedNumber)
{
    // 20 exported boluses -> sequence numbers 1..60 (last entry starts at 58)
    EXPECT_EQ(run(from(0x33, 60U)), (Bytes{0x0F, 0x0F, 0x33, 0xF0}));
    EXPECT_EQ(mNumbers, (std::vector<uint32_t>{60U}));
    EXPECT_EQ(run(from(0x33, 57U)), (Bytes{0x0F, 0x0F, 0x33, 0xF0}));
    EXPECT_EQ(mNumbers, (std::vector<uint32_t>{57U, 58U, 59U, 60U}));
    EXPECT_EQ(run(from(0x5A, 59U)), (Bytes{0x66, 0x0F, 2, 0, 0, 0}));
}

TEST_F(HistoryExportTest, sync_Should_SayThatNothingIsNew)
{
    EXPECT_EQ(run(from(0x33, 61U)), (Bytes{0x0F, 0x0F, 0x33, 0x06}));
    EXPECT_EQ(run(from(0x33, UINT32_MAX)), (Bytes{0x0F, 0x0F, 0x33, 0x06}));
    EXPECT_EQ(run(from(0x5A, 61U)), (Bytes{0x66, 0x0F, 0, 0, 0, 0}));
    mEnd = 0U;
    EXPECT_EQ(run({0x33, 0x33, 0x0F}), (Bytes{0x0F, 0x0F, 0x33, 0x06}));
}

TEST_F(HistoryExportTest, export_Should_SkipWhatWasOverwrittenInTheMeantime)
{
    // Arrange: 16 exported entries on first page -> sequences 1..48, next request starts at 49
    const Bytes request = {0x33, 0x33, 0x0F};
    mExport.start(request.data(), request.size());
    HistoryExport::Step step = mExport.next();
    mExport.onPage(read(step.firstSequence));
    while ((step = mExport.next()).action == Action::SEND_RECORD)
    {
        mExport.recordSent();
    }
    ASSERT_EQ(step.firstSequence, 49U);

    // Act: older entries up to index 36 (18 exported -> seq 55) were overwritten
    mOldest = 36U;
    mExport.onPage(read(step.firstSequence));

    // Assert: export resumes cleanly at the oldest surviving record (seq 55)
    EXPECT_EQ(mExport.next().packet.data[2], 55U);
}

TEST_F(HistoryExportTest, export_Should_NotReportSuccess_When_APageCannotBeRead)
{
    mReadable = false;
    EXPECT_EQ(run({0x33, 0x33, 0x0F}), (Bytes{0x0F, 0x0F, 0x33, 0x08}));
    EXPECT_EQ(run({0x5A, 0x33, 0x0F}), (Bytes{0x0F, 0x0F, 0x5A, 0x08}));
}

TEST_F(HistoryExportTest, page_Should_BeIgnored_When_ItIsNotAwaited)
{
    const Bytes request = from(0x33, 64U);
    mExport.start(request.data(), request.size());
    EXPECT_EQ(mExport.next().firstSequence, 64U);
    mExport.onPage(read(0U));
    EXPECT_EQ(mExport.next().action, Action::WAIT);
    mExport.reset();
    mExport.onPage(read(64U));
    EXPECT_EQ(mExport.next().action, Action::WAIT);
}

TEST_F(HistoryExportTest, badRequests_Should_GetTheErrorOfTheStandard)
{
    const auto error = [](uint8_t opCode, uint8_t code) { return Bytes{0x0F, 0x0F, opCode, code}; };
    EXPECT_EQ(run({0x3C, 0x33, 0x0F}), error(0x3C, 0x02)); // Delete
    EXPECT_EQ(run({0x99, 0x0F}), error(0x99, 0x02));
    EXPECT_EQ(run({0x33, 0x0F}), error(0x33, 0x03));
    for (const uint8_t unsupported : {0x3C, 0x5A, 0x66, 0x69, 0x00})
    {
        EXPECT_EQ(run({0x33, unsupported, 0x0F, 1, 0, 0, 0}), error(0x33, 0x04));
    }
    EXPECT_EQ(run({0x33, 0x33}), error(0x33, 0x05));
    EXPECT_EQ(run({0x33, 0x33, 0x0F, 0}), error(0x33, 0x05));
    EXPECT_EQ(run({0x33, 0x55, 0x0F, 1, 0, 0}), error(0x33, 0x05));
    EXPECT_EQ(run({0x33, 0x33, 0x33}), error(0x33, 0x09)); // Filter by time
    EXPECT_EQ(run({0x55, 0x33}), error(0x55, 0x03));
    EXPECT_EQ(run({0x55, 0x0F}), error(0x55, 0xF0));
}
