#include "IdsCommandHandler.h"

#include <array>
#include <cmath>
#include <functional>
#include <gtest/gtest.h>
#include <random>
#include <utils/sfloat.h>
#include <vector>

namespace
{
    using Bytes = std::vector<uint8_t>;
    constexpr time_t NOW = 1798968615;
    constexpr uint16_t SFLOAT_NAN = 0x07FF;

    constexpr uint8_t NOT_SUPPORTED = 0x70;
    constexpr uint8_t INVALID = 0x71;
    constexpr uint8_t NOT_COMPLETED = 0x72;
    constexpr uint8_t OUT_OF_RANGE = 0x73;
    constexpr uint8_t NOT_APPLICABLE = 0x74;
    constexpr uint8_t PLAUSIBILITY = 0x75;
    constexpr uint8_t MAX_BOLUSES = 0x76;

    Bytes bytes(const IdsPacket &packet)
    {
        return Bytes(packet.data.begin(), packet.data.begin() + packet.length);
    }

    Bytes operator+(Bytes a, const Bytes &b)
    {
        a.insert(a.end(), b.begin(), b.end());
        return a;
    }

    Bytes le16(uint16_t value)
    {
        return {static_cast<uint8_t>(value & 0xFFU), static_cast<uint8_t>(value >> 8U)};
    }

    Bytes units(float value)
    {
        return le16(SFloat(value).value());
    }

    Bytes code(uint16_t request, uint8_t result)
    {
        return le16(0x0F55) + le16(request) + Bytes{result};
    }

    Bytes bolus(uint8_t flags, float amount, const Bytes &rest = {0, 0, 0, 0}, uint8_t type = 0x33)
    {
        return Bytes{0x4B, 0x11, flags, type} + units(amount) + rest;
    }

    Bytes tbr(uint8_t flags, float rate, uint16_t minutes, const Bytes &rest = {})
    {
        return Bytes{0xFF, 0x0F, flags, 0x33} + units(rate) + le16(minutes) + rest;
    }

    Bytes block(uint16_t minutes, float rate)
    {
        return le16(minutes) + units(rate);
    }

    Bytes profileWrite(uint8_t flags, uint8_t index, const Bytes &blocks, uint8_t number = 1)
    {
        return Bytes{0xCC, 0x0F, flags, number, index} + blocks;
    }

    // The example profile of IDS 10.1
    const Bytes FIRST_BLOCKS = block(180, 1.0f) + block(330, 1.5f) + block(345, 2.0f);
    const Bytes LAST_BLOCKS = block(345, 0.5f) + block(240, 1.0f);
} // namespace

class IdsCommandHandlerTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        mPump.activeBasalTemplate = 0U;
        mPump.configuredBasalTemplates = 0U;
        mPump.basalTemplateRevision = 7U;
    }

    IdsCommandHandler::Outcome send(const Bytes &request)
    {
        (void)mModel.onTherapySnapshot(mPump);
        return mHandler.handle(request.data(), request.size(), mModel, NOW);
    }

    /// A command that must be refused without asking the pump.
    void expectRefused(const Bytes &request, uint8_t result)
    {
        const auto outcome = send(request);
        const uint16_t opCode = static_cast<uint16_t>(request[0] | (request[1] << 8U));
        EXPECT_EQ(bytes(outcome.response), code(opCode, result)) << ::testing::PrintToString(request);
        EXPECT_TRUE(std::holds_alternative<std::monostate>(outcome.event));
        EXPECT_FALSE(mHandler.isWaiting());
    }

    template <typename Event> Event expectEvent(const Bytes &request)
    {
        const auto outcome = send(request);
        EXPECT_EQ(outcome.response.length, 0U);
        EXPECT_TRUE(std::holds_alternative<Event>(outcome.event)) << ::testing::PrintToString(request);
        const Event *event = std::get_if<Event>(&outcome.event);
        return (event != nullptr) ? *event : Event{};
    }

    Bytes answer(const RequestId &request, RequestKind kind, SafetyRejectReason reason, uint16_t bolusId = 0U)
    {
        return bytes(mHandler.onAnswer({request, kind, reason == SafetyRejectReason::NONE, reason, bolusId}, mPump));
    }

    IdsCommandHandler::Outcome answerView(const BasalTemplateView &view)
    {
        return mHandler.onTemplateView(view);
    }

    IdsCommandHandler mHandler;
    IdsReadModel mModel;
    PumpTherapySnapshot mPump{};
};

TEST_F(IdsCommandHandlerTest, bolus_Should_BePassedOn_And_AnsweredWithItsId)
{
    // Act: meal reason and "commanded" activation type
    const auto request = expectEvent<BolusRequest>(bolus(0x14, 1.25f, {0, 0, 0, 0, 0x5A}));

    // Assert
    EXPECT_FLOAT_EQ(request.amount, 1.25f);
    EXPECT_EQ(request.timestamp, NOW);
    EXPECT_EQ(request.request.source, RequestSource::PHONE);
    EXPECT_EQ(request.activationType, BolusActivationType::COMMANDED);
    EXPECT_EQ(answer(request.request, RequestKind::BOLUS, SafetyRejectReason::NONE, 0x0102), (Bytes{0x77, 0x11, 2, 1}));
    EXPECT_EQ(expectEvent<BolusRequest>(bolus(0, 1.0f)).activationType, BolusActivationType::UNDETERMINED);
}

TEST_F(IdsCommandHandlerTest, bolus_Should_BeRefused_When_TheOperandIsWrong)
{
    for (const uint8_t flags : {0x01, 0x02, 0x20, 0x40, 0x80}) // Delay, template and reserved
    {
        expectRefused(bolus(flags, 1.0f), INVALID);
    }
    expectRefused(bolus(0, 1.0f, {0, 0, 0, 0}, 0x3C), INVALID);    // Extended
    expectRefused(bolus(0, 1.0f, {0x01, 0, 0, 0}), INVALID);       // Extended amount
    expectRefused(bolus(0, 1.0f, {0, 0, 0x01, 0}), INVALID);       // Duration
    expectRefused(bolus(0, 1.0f, {0, 0, 0, 0, 0x5A}), INVALID);    // Type without its flag
    expectRefused(bolus(0x04, 1.0f, {0, 0, 0, 0}), INVALID);       // Flag without its type
    expectRefused(bolus(0x04, 1.0f, {0, 0, 0, 0, 0x5B}), INVALID); // Unknown type
    expectRefused(Bytes{0x4B, 0x11, 0, 0x33} + le16(SFLOAT_NAN) + Bytes(4), INVALID);
    expectRefused(Bytes{0x4B, 0x11, 0, 0x33} + le16(0x07FE) + Bytes(4), INVALID); // Infinite
    expectRefused(bolus(0, 0.0f), OUT_OF_RANGE);
    expectRefused(bolus(0, -1.0f), OUT_OF_RANGE);
}

TEST_F(IdsCommandHandlerTest, cancelBolus_Should_AnswerWithTheId)
{
    const auto request = expectEvent<CancelBolus>({0x78, 0x11, 0x34, 0x12});
    EXPECT_EQ(request.bolusId, 0x1234);
    EXPECT_EQ(answer(request.request, RequestKind::CANCEL_BOLUS, SafetyRejectReason::NONE, 0x1234),
              (Bytes{0x87, 0x11, 0x34, 0x12}));
    const auto old = expectEvent<CancelBolus>({0x78, 0x11, 0x01, 0x00});
    EXPECT_EQ(answer(old.request, RequestKind::CANCEL_BOLUS, SafetyRejectReason::UNKNOWN_BOLUS_ID),
              code(0x1178, NOT_APPLICABLE));
}

TEST_F(IdsCommandHandlerTest, tempBasal_Should_BePassedOn)
{
    const auto first = expectEvent<TempBasalRequest>(tbr(0, 0.0f, 30));
    EXPECT_FLOAT_EQ(first.rateUph, 0.0f);
    EXPECT_EQ(first.durationMinutes, 30U);
    EXPECT_EQ(first.start, TempBasalStart::NEW_ONLY);
    EXPECT_EQ(answer(first.request, RequestKind::TEMP_BASAL, SafetyRejectReason::NONE), code(0x0FFF, 0x0F));

    const auto change = expectEvent<TempBasalRequest>(tbr(0x06, 2.5f, 1440, {0x55}));
    EXPECT_FLOAT_EQ(change.rateUph, 2.5f);
    EXPECT_EQ(change.start, TempBasalStart::CHANGE_ONLY);
    EXPECT_EQ(answer(change.request, RequestKind::TEMP_BASAL, SafetyRejectReason::NO_ACTIVE_TBR),
              code(0x0FFF, NOT_APPLICABLE));

    const auto cancel = expectEvent<CancelTempBasal>({0x11, 0x11});
    EXPECT_EQ(answer(cancel.request, RequestKind::CANCEL_TEMP_BASAL, SafetyRejectReason::NONE), code(0x1111, 0x0F));
}

TEST_F(IdsCommandHandlerTest, tempBasal_Should_BeRefused_When_TheOperandIsWrong)
{
    expectRefused(tbr(0x01, 1.0f, 30, {1}), INVALID);                            // Template
    expectRefused(tbr(0x08, 1.0f, 30), INVALID);                                 // Reserved
    expectRefused(tbr(0x02, 1.0f, 30, {0x34}), INVALID);                         // Unknown context
    expectRefused(tbr(0x02, 1.0f, 30), INVALID);                                 // Context missing
    expectRefused(Bytes{0xFF, 0x0F, 0, 0x3C} + units(1.0f) + le16(30), INVALID); // Relative
    expectRefused(Bytes{0xFF, 0x0F, 0, 0x33} + le16(SFLOAT_NAN) + le16(30), INVALID);
    expectRefused(tbr(0, 1.0f, 0), OUT_OF_RANGE);
    expectRefused(tbr(0, 1.0f, 1441), OUT_OF_RANGE);
    expectRefused(tbr(0, -1.0f, 30), OUT_OF_RANGE);
    expectRefused({0x11, 0x11, 0x00}, INVALID);
}

TEST_F(IdsCommandHandlerTest, therapyState_Should_OnlyTakeStopAndRun)
{
    const auto stop = expectEvent<StopTherapy>({0x5A, 0x0F, 0x33});
    EXPECT_EQ(answer(stop.request, RequestKind::STOP_THERAPY, SafetyRejectReason::NONE), code(0x0F5A, 0x0F));
    const auto run = expectEvent<ResumeTherapy>({0x5A, 0x0F, 0x55});
    EXPECT_EQ(answer(run.request, RequestKind::RESUME_THERAPY, SafetyRejectReason::RESERVOIR_DETACHED),
              code(0x0F5A, NOT_APPLICABLE));
    for (const uint8_t state : {0x0F, 0x3C, 0x00, 0xFF}) // Undetermined, Pause and unknown
    {
        expectRefused({0x5A, 0x0F, state}, INVALID);
    }
    expectRefused({0x5A, 0x0F}, INVALID);
}

TEST_F(IdsCommandHandlerTest, reasons_Should_BecomeTheRightResponse)
{
    const std::vector<std::pair<SafetyRejectReason, uint8_t>> expected = {
        {SafetyRejectReason::EXCEEDS_MAX_SINGLE_BOLUS, OUT_OF_RANGE},
        {SafetyRejectReason::EXCEEDS_MAX_BASAL_RATE, OUT_OF_RANGE},
        {SafetyRejectReason::EXCEEDS_MAX_HOURLY_DELIVERY, OUT_OF_RANGE},
        {SafetyRejectReason::PUMP_BUSY, NOT_COMPLETED}, // A basal dose or a full queue
        {SafetyRejectReason::INVALID_INPUT, INVALID},
        {SafetyRejectReason::STORAGE_ERROR, NOT_COMPLETED},
        {SafetyRejectReason::CANCELED, NOT_COMPLETED},
        {SafetyRejectReason::REQUEST_TOO_OLD, NOT_COMPLETED},
        {SafetyRejectReason::BELOW_MIN_BOLUS, OUT_OF_RANGE},
        {SafetyRejectReason::THERAPY_STOPPED, NOT_APPLICABLE},
        {SafetyRejectReason::USB_WEAR_INTERLOCK, NOT_APPLICABLE},
        {SafetyRejectReason::CLOCK_JUMP, NOT_APPLICABLE},
        {SafetyRejectReason::FAULT_LOCKOUT, NOT_APPLICABLE},
        {SafetyRejectReason::INSUFFICIENT_RESERVOIR, NOT_APPLICABLE},
    };
    for (const auto &[reason, result] : expected)
    {
        const auto request = expectEvent<BolusRequest>(bolus(0, 1.0f));
        EXPECT_EQ(answer(request.request, RequestKind::BOLUS, reason), code(0x114B, result));
    }
    mPump.activeBolusId = 5U;
    const auto second = expectEvent<BolusRequest>(bolus(0, 1.0f));
    EXPECT_EQ(answer(second.request, RequestKind::BOLUS, SafetyRejectReason::PUMP_BUSY), code(0x114B, MAX_BOLUSES));
    const auto cancel = expectEvent<CancelTempBasal>({0x11, 0x11});
    EXPECT_EQ(answer(cancel.request, RequestKind::CANCEL_TEMP_BASAL, SafetyRejectReason::PUMP_BUSY),
              code(0x1111, NOT_COMPLETED));
}

TEST_F(IdsCommandHandlerTest, answer_Should_BeIgnored_When_ItIsForSomethingElse)
{
    const auto first = expectEvent<BolusRequest>(bolus(0, 1.0f));
    mHandler.abandon();
    EXPECT_TRUE(answer(first.request, RequestKind::BOLUS, SafetyRejectReason::NONE, 1U).empty());

    const auto second = expectEvent<BolusRequest>(bolus(0, 1.0f));
    EXPECT_TRUE(answer(first.request, RequestKind::BOLUS, SafetyRejectReason::NONE, 1U).empty());
    const RequestId fromScreen{RequestSource::PUMP_SCREEN, second.request.number};
    EXPECT_TRUE(answer(fromScreen, RequestKind::BOLUS, SafetyRejectReason::NONE, 1U).empty());
    EXPECT_TRUE(mHandler.isWaiting());
    EXPECT_FALSE(answer(second.request, RequestKind::BOLUS, SafetyRejectReason::NONE, 2U).empty());
    EXPECT_TRUE(answer(second.request, RequestKind::BOLUS, SafetyRejectReason::NONE, 2U).empty());
}

TEST_F(IdsCommandHandlerTest, availableBoluses_Should_FollowThePump)
{
    EXPECT_EQ(bytes(send({0x88, 0x11}).response), (Bytes{0xB4, 0x11, 0x00}));
    mPump.deliveryReady = true;
    EXPECT_EQ(bytes(send({0x88, 0x11}).response), (Bytes{0xB4, 0x11, 0x01}));
    mPump.activeMode = PumpActiveMode::DELIVERING_BOLUS;
    EXPECT_EQ(bytes(send({0x88, 0x11}).response), (Bytes{0xB4, 0x11, 0x00}));
}

TEST_F(IdsCommandHandlerTest, profile_Should_BeWrittenInParts_And_ReadBackTheSame)
{
    // Act
    EXPECT_EQ(bytes(send(profileWrite(0x06, 1, FIRST_BLOCKS)).response), (Bytes{0xF0, 0x0F, 0, 1, 1}));
    const auto update = expectEvent<BasalProfileUpdate>(profileWrite(0x03, 4, LAST_BLOCKS));

    // Assert
    EXPECT_EQ(update.templateNumber, 1U);
    EXPECT_EQ(update.expectedRevision, 7U);
    const BasalProfile &profile = update.profile;
    ASSERT_EQ(profile.segmentCount, 5U);
    const std::array<uint16_t, 5> starts = {0, 180, 510, 855, 1200};
    const std::array<float, 5> rates = {1.0f, 1.5f, 2.0f, 0.5f, 1.0f};
    for (size_t i = 0U; i < starts.size(); ++i)
    {
        EXPECT_EQ(profile.segments[i].startMinuteOfDay, starts[i]);
        EXPECT_FLOAT_EQ(profile.segments[i].rateUph, rates[i]);
    }
    EXPECT_EQ(answer(update.request, RequestKind::BASAL_PROFILE, SafetyRejectReason::NONE),
              (Bytes{0xF0, 0x0F, 1, 1, 4}));

    mPump.activeBasalTemplate = 1U;
    mPump.configuredBasalTemplates = 0x01U;
    const auto readReq = expectEvent<BasalTemplateRead>({0xAA, 0x0F, 0x01});
    EXPECT_EQ(readReq.templateNumber, 1U);
    const auto read =
        mHandler.onTemplateView(BasalTemplateView{readReq.request, 1U, true, SafetyRejectReason::NONE, 1U, profile});
    ASSERT_EQ(read.dataPackets, 2U);
    EXPECT_EQ(bytes(mHandler.dataPacket(0)), (Bytes{0xC3, 0x0F, 0x03, 1, 1}) + FIRST_BLOCKS);
    EXPECT_EQ(bytes(mHandler.dataPacket(1)), (Bytes{0xC3, 0x0F, 0x01, 1, 4}) + LAST_BLOCKS);
    EXPECT_EQ(bytes(read.response), code(0x0FAA, 0x0F));
}

TEST_F(IdsCommandHandlerTest, profile_Should_Take24Blocks_InAnyOrder)
{
    const Bytes hours = block(60, 0.5f) + block(60, 0.5f) + block(60, 0.5f);
    for (uint8_t index = 4U; index <= 22U; index += 3U)
    {
        EXPECT_EQ(send(profileWrite(0x06, index, hours)).response.data[0], 0xF0);
    }
    const auto update = expectEvent<BasalProfileUpdate>(profileWrite(0x07, 1, hours));
    EXPECT_EQ(update.profile.segmentCount, 24U);
    EXPECT_TRUE(update.profile.isValid());

    mPump.activeBasalTemplate = 1U;
    mPump.configuredBasalTemplates = 0x01U;
    const auto readReq = expectEvent<BasalTemplateRead>({0xAA, 0x0F, 0x01});
    EXPECT_EQ(
        mHandler
            .onTemplateView(BasalTemplateView{readReq.request, 1U, true, SafetyRejectReason::NONE, 1U, update.profile})
            .dataPackets,
        IdsCommandHandler::MAX_DATA_PACKETS);
}

TEST_F(IdsCommandHandlerTest, profile_Should_BeRefused_When_ItIsNotPlausible)
{
    expectRefused(profileWrite(0x01, 1, block(1439, 1.0f)), PLAUSIBILITY);
    expectRefused(profileWrite(0x03, 1, block(1440, 1.0f) + block(1, 1.0f)), PLAUSIBILITY);
    expectRefused(profileWrite(0x01, 2, block(1440, 1.0f)), PLAUSIBILITY); // Block 1 is missing

    // The same block twice, which also drops the first part
    (void)send(profileWrite(0x06, 1, FIRST_BLOCKS));
    expectRefused(profileWrite(0x00, 3, block(585, 1.0f)), PLAUSIBILITY);
    expectRefused(profileWrite(0x03, 4, LAST_BLOCKS), PLAUSIBILITY);
}

TEST_F(IdsCommandHandlerTest, profile_Should_BeDropped_When_SomethingComesInBetween)
{
    const std::vector<std::function<void()>> interruptions = {
        [this] { (void)send({0x88, 0x11}); },
        [this] { expectRefused({0x66, 0x0F}, NOT_SUPPORTED); },
        [this] { expectRefused(profileWrite(0x04, 4, LAST_BLOCKS), INVALID); },
        [this] { mHandler.abortTransfer(); },
        [this] { mHandler.abandon(); },
    };
    for (const auto &interrupt : interruptions)
    {
        (void)send(profileWrite(0x06, 1, FIRST_BLOCKS));
        interrupt();
        expectRefused(profileWrite(0x03, 4, LAST_BLOCKS), PLAUSIBILITY);
    }
}

TEST_F(IdsCommandHandlerTest, profile_Should_BeRefused_When_TheOperandIsWrong)
{
    const Bytes day = block(1440, 1.0f);
    expectRefused(profileWrite(0x01, 1, day, 4), OUT_OF_RANGE);
    expectRefused(profileWrite(0x01, 0, day), OUT_OF_RANGE);
    expectRefused(profileWrite(0x01, 25, day), OUT_OF_RANGE);
    expectRefused(profileWrite(0x03, 24, day + day), OUT_OF_RANGE);
    expectRefused(profileWrite(0x01, 1, block(0, 1.0f)), OUT_OF_RANGE);
    expectRefused(profileWrite(0x01, 1, block(1441, 1.0f)), OUT_OF_RANGE);
    expectRefused(profileWrite(0x01, 1, block(1440, -1.0f)), OUT_OF_RANGE);
    expectRefused(profileWrite(0x01, 1, le16(1440) + le16(SFLOAT_NAN)), INVALID);
    expectRefused(profileWrite(0x09, 1, day), INVALID);
    expectRefused(profileWrite(0x05, 1, day + day), INVALID); // Third block without a second
    expectRefused(profileWrite(0x03, 1, day), INVALID);
    expectRefused({0xAA, 0x0F, 0x04}, OUT_OF_RANGE);
    expectRefused({0xAA, 0x0F}, INVALID);
    expectRefused({0xAA, 0x0F, 0x01}, NOT_APPLICABLE); // The pump has no profile yet
}

TEST_F(IdsCommandHandlerTest, templates_Should_ShowAllSlotsAndTheSelectedProfile)
{
    EXPECT_EQ(bytes(send({0x48, 0x12}).response), (Bytes{0x74, 0x12, 0}));
    expectRefused({0x2E, 0x12, 1, 1}, NOT_APPLICABLE);
    (void)send({0xEE, 0x11});
    EXPECT_EQ(bytes(mHandler.dataPacket(0)), (Bytes{0x12, 0x12, 0x33, 1, 3, 24, 0x15}));

    mPump.activeBasalTemplate = 3U;
    mPump.configuredBasalTemplates = 0x05U;
    const auto status = send({0xEE, 0x11});
    EXPECT_EQ(status.dataPackets, 1U);
    EXPECT_EQ(bytes(mHandler.dataPacket(0)), (Bytes{0x12, 0x12, 0x33, 1, 3, 24, 0x37}));
    EXPECT_EQ(bytes(status.response), code(0x11EE, 0x0F));
    EXPECT_EQ(bytes(send({0x48, 0x12}).response), (Bytes{0x74, 0x12, 1, 3}));
    expectRefused({0x2E, 0x12, 1, 2}, NOT_APPLICABLE);
    expectRefused({0x2E, 0x12, 2, 1, 1}, NOT_APPLICABLE);
    expectRefused({0x2E, 0x12, 2, 1}, INVALID);
    expectRefused({0x2E, 0x12, 0}, INVALID);
    expectRefused({0x2E, 0x12, 15}, INVALID);
    expectRefused({0x1D, 0x12, 2, 1, 3}, NOT_APPLICABLE);
    expectRefused({0x1D, 0x12, 2, 1, 2}, NOT_APPLICABLE);
    expectRefused({0x1D, 0x12, 2, 1, 4}, NOT_APPLICABLE);
    expectRefused({0x1D, 0x12, 2, 1, 1}, NOT_APPLICABLE);
}

TEST_F(IdsCommandHandlerTest, templates_Should_RespondToActivationAndResetAfterPumpAnswers)
{
    mPump.activeBasalTemplate = 3U;
    mPump.configuredBasalTemplates = 0x07U;
    const auto activate = expectEvent<BasalTemplateActivate>({0x2E, 0x12, 1, 1});
    EXPECT_EQ(activate.templateNumber, 1U);
    EXPECT_EQ(answer(activate.request, RequestKind::BASAL_TEMPLATE_ACTIVATE, SafetyRejectReason::NONE),
              (Bytes{0x47, 0x12, 1, 1}));

    mPump.activeBasalTemplate = 1U;
    const auto reset = expectEvent<BasalTemplateReset>({0x1D, 0x12, 2, 3, 2});
    EXPECT_EQ(reset.templateMask, 0x06U);
    EXPECT_EQ(answer(reset.request, RequestKind::BASAL_TEMPLATE_RESET, SafetyRejectReason::NONE),
              (Bytes{0x21, 0x12, 2, 3, 2}));
}

TEST_F(IdsCommandHandlerTest, profile_Should_ReadOneInactiveSlotAndMatchTheReply)
{
    mPump.activeBasalTemplate = 1U;
    mPump.configuredBasalTemplates = 0x03U;
    expectRefused({0xAA, 0x0F, 0x03}, NOT_APPLICABLE);
    const auto read = expectEvent<BasalTemplateRead>({0xAA, 0x0F, 0x02});
    EXPECT_EQ(read.templateNumber, 2U);
    EXPECT_TRUE(mHandler.isWaiting());

    BasalTemplateView view{};
    view.request = read.request;
    view.templateNumber = 3U;
    EXPECT_EQ(answerView(view).response.length, 0U);
    EXPECT_TRUE(mHandler.isWaiting());

    view.templateNumber = 2U;
    view.accepted = true;
    view.profile.segmentCount = 1U;
    view.profile.segments[0] = {0, 0.5f};
    const auto outcome = answerView(view);
    ASSERT_EQ(outcome.dataPackets, 1U);
    EXPECT_EQ(bytes(mHandler.dataPacket(0)), (Bytes{0xC3, 0x0F, 0, 2, 1}) + block(1440, 0.5f));
    EXPECT_EQ(bytes(outcome.response), code(0x0FAA, 0x0F));
    EXPECT_FALSE(mHandler.isWaiting());
    EXPECT_EQ(answerView(view).response.length, 0U);
}

TEST_F(IdsCommandHandlerTest, profile_Should_RejectMixedSlotsAndCarryTheStartingRevision)
{
    EXPECT_EQ(bytes(send(profileWrite(0x06, 1, FIRST_BLOCKS, 2)).response), (Bytes{0xF0, 0x0F, 0, 2, 1}));
    expectRefused(profileWrite(0x03, 4, LAST_BLOCKS, 3), PLAUSIBILITY);
    expectRefused(profileWrite(0x03, 4, LAST_BLOCKS, 2), PLAUSIBILITY);

    (void)send(profileWrite(0x06, 1, FIRST_BLOCKS, 3));
    ++mPump.basalTemplateRevision;
    const auto update = expectEvent<BasalProfileUpdate>(profileWrite(0x03, 4, LAST_BLOCKS, 3));
    EXPECT_EQ(update.templateNumber, 3U);
    EXPECT_EQ(update.expectedRevision, 7U);
    EXPECT_EQ(answer(update.request, RequestKind::BASAL_PROFILE, SafetyRejectReason::STALE_REQUEST),
              code(0x0FCC, NOT_COMPLETED));
}

TEST_F(IdsCommandHandlerTest, commandData_Should_BeNeededForTwoCommands)
{
    const Bytes read = {0xAA, 0x0F, 0x01};
    const Bytes status = {0xEE, 0x11};
    const Bytes cancel = {0x11, 0x11};
    EXPECT_TRUE(IdsCommandHandler::usesCommandData(read.data(), read.size()));
    EXPECT_TRUE(IdsCommandHandler::usesCommandData(status.data(), status.size()));
    EXPECT_FALSE(IdsCommandHandler::usesCommandData(cancel.data(), cancel.size()));
    EXPECT_FALSE(IdsCommandHandler::usesCommandData(read.data(), 1U));
    EXPECT_FALSE(IdsCommandHandler::usesCommandData(nullptr, 2U));
}

TEST_F(IdsCommandHandlerTest, unknownCommands_Should_BeRefused)
{
    expectRefused({0x66, 0x0F}, NOT_SUPPORTED); // Flight mode
    expectRefused({0x00, 0x00}, NOT_SUPPORTED);
    expectRefused({0x7B, 0x12, 0, 0}, NOT_SUPPORTED); // Start priming
    EXPECT_EQ(mHandler.handle(nullptr, 0U, mModel, NOW).response.length, 5U);
}

TEST_F(IdsCommandHandlerTest, randomBytes_Should_NeverGiveAnInvalidRequest)
{
    const std::vector<uint16_t> opCodes = {0x0F5A, 0x0F69, 0x0F99, 0x0FAA, 0x0FCC, 0x0FFF, 0x1111, 0x114B,
                                           0x1178, 0x1188, 0x11EE, 0x121D, 0x122E, 0x1248, 0x0F66};
    std::mt19937 random(1);
    for (int round = 0; round < 200000; ++round)
    {
        Bytes request = le16(opCodes[random() % opCodes.size()]);
        const size_t length = random() % 16U;
        for (size_t i = 0U; i < length; ++i)
        {
            // Mostly values that mean something, to get past the first checks
            static constexpr std::array<uint8_t, 10> COMMON = {0, 1, 2, 3, 4, 0x33, 0x55, 0x5A, 0xF0, 0x07};
            request.push_back((random() % 4U != 0U) ? COMMON[random() % COMMON.size()] : random() & 0xFFU);
        }
        const auto outcome = send(request);
        ASSERT_NE(outcome.response.length > 0U, mHandler.isWaiting());
        ASSERT_LE(outcome.dataPackets, IdsCommandHandler::MAX_DATA_PACKETS);
        if (const auto *event = std::get_if<BolusRequest>(&outcome.event))
        {
            ASSERT_TRUE(std::isfinite(event->amount) && event->amount > 0.0f);
        }
        if (const auto *event = std::get_if<TempBasalRequest>(&outcome.event))
        {
            ASSERT_TRUE(std::isfinite(event->rateUph) && event->rateUph >= 0.0f);
            ASSERT_TRUE(event->durationMinutes > 0U && event->durationMinutes <= 1440U);
        }
        if (const auto *event = std::get_if<BasalProfileUpdate>(&outcome.event))
        {
            ASSERT_TRUE(event->profile.isValid(1e12f));
        }
        mHandler.abandon();
    }
}

TEST_F(IdsCommandHandlerTest, alarms_Should_BeSnoozedAndConfirmedById)
{
    // Arrange
    mModel.setFirstAnnunciationId(0x1234);
    mPump.annunciations.updateAnnunciation(AnnunciationType::OCCLUSION_DETECTED, false);

    // Act and assert
    const auto snooze = send({0x69, 0x0F, 0x34, 0x12});
    EXPECT_EQ(snooze.response.length, 0U);
    ASSERT_TRUE(std::holds_alternative<AlarmSnooze>(snooze.event));
    const auto &snoozeEv = std::get<AlarmSnooze>(snooze.event);
    EXPECT_EQ(snoozeEv.annunciation, AnnunciationType::OCCLUSION_DETECTED);
    const IdsPacket snoozeResp =
        mHandler.onAnswer(RequestAnswer{snoozeEv.request, RequestKind::ALARM_SNOOZE, true}, mPump);
    EXPECT_EQ(bytes(snoozeResp), (Bytes{0x96, 0x0F, 0x34, 0x12}));

    const auto confirm = send({0x99, 0x0F, 0x34, 0x12});
    EXPECT_EQ(confirm.response.length, 0U);
    ASSERT_TRUE(std::holds_alternative<AlarmAcknowledge>(confirm.event));
    const auto &confirmEv = std::get<AlarmAcknowledge>(confirm.event);
    EXPECT_EQ(confirmEv.annunciation, AnnunciationType::OCCLUSION_DETECTED);
    const IdsPacket confirmResp =
        mHandler.onAnswer(RequestAnswer{confirmEv.request, RequestKind::ALARM_ACK, true}, mPump);
    EXPECT_EQ(bytes(confirmResp), (Bytes{0xA5, 0x0F, 0x34, 0x12}));

    // Busy rejection (e.g. full command queue) must return PROCEDURE_NOT_COMPLETED
    const auto busyConfirm = send({0x99, 0x0F, 0x34, 0x12});
    ASSERT_TRUE(std::holds_alternative<AlarmAcknowledge>(busyConfirm.event));
    const IdsPacket busyResp =
        mHandler.onAnswer(RequestAnswer{std::get<AlarmAcknowledge>(busyConfirm.event).request, RequestKind::ALARM_ACK,
                                        false, SafetyRejectReason::PUMP_BUSY},
                          mPump);
    EXPECT_EQ(bytes(busyResp), (Bytes{0x55, 0x0F, 0x99, 0x0F, NOT_COMPLETED}));

    for (const uint8_t opCode : {0x69, 0x99})
    {
        expectRefused({opCode, 0x0F, 0x35, 0x12}, NOT_APPLICABLE); // Never given out
        expectRefused({opCode, 0x0F, 0x34}, INVALID);
    }
    (void)mPump.annunciations.acknowledgeAnnunciation(AnnunciationType::OCCLUSION_DETECTED);
    expectRefused({0x69, 0x0F, 0x34, 0x12}, NOT_APPLICABLE); // Confirmed already
    expectRefused({0x99, 0x0F, 0x34, 0x12}, NOT_APPLICABLE);
}

TEST_F(IdsCommandHandlerTest, setFlightMode_Should_ReturnSuccessAndFlagEntryWithoutPumpEvent)
{
    // Act
    const auto outcome = send({0x66, 0x0F});

    // Assert
    EXPECT_EQ(bytes(outcome.response), code(0x0F66, 0x0F));
    EXPECT_TRUE(outcome.enterFlightMode);
    EXPECT_TRUE(std::holds_alternative<std::monostate>(outcome.event));
    EXPECT_FALSE(mHandler.isWaiting());

    // Extra operand bytes are rejected with INVALID_OPERAND and do not enter flight mode.
    const auto bad = send({0x66, 0x0F, 0x00});
    EXPECT_EQ(bytes(bad.response), code(0x0F66, INVALID));
    EXPECT_FALSE(bad.enterFlightMode);
    EXPECT_TRUE(std::holds_alternative<std::monostate>(bad.event));
}
