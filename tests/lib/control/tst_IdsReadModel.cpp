#include "IdsReadModel.h"

#include <gtest/gtest.h>
#include <utility>
#include <utils/sfloat.h>
#include <vector>

namespace
{
    constexpr time_t NOW = 1798968615;
    constexpr uint8_t RUN = 0x55;
    constexpr uint8_t STOP = 0x33;

    using Bytes = std::vector<uint8_t>;

    Bytes bytes(const IdsPacket &packet)
    {
        return Bytes(packet.data.begin(), packet.data.begin() + packet.length);
    }

    void addSFloat(Bytes &out, float value)
    {
        const uint16_t raw = SFloat(value).value();
        out.push_back(static_cast<uint8_t>(raw & 0xFFU));
        out.push_back(static_cast<uint8_t>(raw >> 8U));
    }

    PumpTherapySnapshot readyPump()
    {
        PumpTherapySnapshot pump{};
        pump.reservoirAttached = true;
        pump.reservoirLevelKnown = true;
        pump.reservoirLevelUnits = 150.0f;
        pump.primed = true;
        pump.therapyControlState = TherapyControlState::RUN;
        pump.operationalState = OperationalState::READY;
        pump.deliveryReady = true;
        pump.todayValid = true;
        pump.deliveredValid = true;
        pump.scheduledBasalRateUph = 0.8f;
        pump.effectiveBasalRateUph = 0.8f;
        return pump;
    }
} // namespace

class IdsReadModelTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        (void)mModel.onTherapySnapshot(readyPump());
        (void)ask({0x0C, 0x03, 0xFF, 0x00}); // Start without old changes.
    }

    Bytes ask(const Bytes &request, time_t now = NOW)
    {
        return bytes(mModel.handleStatusReader(request.data(), request.size(), now));
    }

    uint8_t therapyState() const
    {
        return mModel.status().data[0];
    }

    IdsReadModel mModel;
};

TEST_F(IdsReadModelTest, status_Should_BeUndetermined_When_PumpHasNotReportedYet)
{
    const IdsReadModel fresh;
    EXPECT_EQ(bytes(fresh.status()), (Bytes{0x0F, 0x0F, 0xFF, 0x07, 0x00}));
}

TEST_F(IdsReadModelTest, status_Should_ShowRunningPumpWithReservoir)
{
    Bytes expected{RUN, 0x96};
    addSFloat(expected, 150.0f);
    expected.push_back(0x01);
    EXPECT_EQ(bytes(mModel.status()), expected);
}

TEST_F(IdsReadModelTest, status_Should_BeStop_When_SafetyChecksBlockDelivery)
{
    // arrange: the motor still reports that it is ready
    PumpTherapySnapshot pump = readyPump();
    pump.deliveryReady = false;

    // act and assert
    (void)mModel.onTherapySnapshot(pump);
    EXPECT_EQ(therapyState(), STOP);
    (void)mModel.onTherapySnapshot(readyPump());
    EXPECT_EQ(therapyState(), RUN);
}

TEST_F(IdsReadModelTest, status_Should_BeStop_When_MotorIsNotReady)
{
    PumpTherapySnapshot pump = readyPump();
    pump.therapyControlState = TherapyControlState::STOP;
    (void)mModel.onTherapySnapshot(pump);
    EXPECT_EQ(therapyState(), STOP);
}

TEST_F(IdsReadModelTest, status_Should_SendNan_When_ReservoirLevelIsUnknown)
{
    PumpTherapySnapshot pump = readyPump();
    pump.reservoirLevelKnown = false;
    (void)mModel.onTherapySnapshot(pump);
    EXPECT_EQ(bytes(mModel.status()), (Bytes{RUN, 0x96, 0xFF, 0x07, 0x01}));

    pump.reservoirLevelKnown = true;
    pump.reservoirAttached = false;
    (void)mModel.onTherapySnapshot(pump);
    EXPECT_EQ(bytes(mModel.status()), (Bytes{RUN, 0x96, 0xFF, 0x07, 0x00}));
}

TEST_F(IdsReadModelTest, updates_Should_ReportNothing_When_NothingChanged)
{
    EXPECT_EQ(mModel.onTherapySnapshot(readyPump()), 0U);
    EXPECT_EQ(bytes(mModel.statusChanged()), (Bytes{0x00, 0x00}));
}

TEST_F(IdsReadModelTest, statusChanged_Should_KeepEveryChangeUntilReset)
{
    // act
    PumpTherapySnapshot pump = readyPump();
    pump.reservoirLevelUnits = 140.0f;
    EXPECT_EQ(mModel.onTherapySnapshot(pump), IdsReadModel::STATUS | IdsReadModel::STATUS_CHANGED);
    pump.scheduledBasalRateUph = 1.0f;
    EXPECT_EQ(mModel.onTherapySnapshot(pump), IdsReadModel::STATUS_CHANGED);

    // assert: reservoir and active basal rate
    EXPECT_EQ(bytes(mModel.statusChanged()), (Bytes{0x24, 0x00}));

    // act: reset the reservoir flag only
    EXPECT_EQ(ask({0x0C, 0x03, 0x04, 0x00}), (Bytes{0x03, 0x03, 0x0C, 0x03, 0x0F}));
    EXPECT_EQ(bytes(mModel.statusChanged()), (Bytes{0x20, 0x00}));
}

TEST_F(IdsReadModelTest, statusChanged_Should_BeSentAgain_When_FlagWasNotResetYet)
{
    PumpTherapySnapshot pump = readyPump();
    pump.reservoirLevelUnits = 140.0f;
    (void)mModel.onTherapySnapshot(pump);
    pump.reservoirLevelUnits = 130.0f;
    EXPECT_NE(mModel.onTherapySnapshot(pump) & IdsReadModel::STATUS_CHANGED, 0U);
}

TEST_F(IdsReadModelTest, statusChanged_Should_FlagTherapyAndBasal_When_DeliveryIsBlocked)
{
    PumpTherapySnapshot pump = readyPump();
    pump.deliveryReady = false;
    (void)mModel.onTherapySnapshot(pump);
    EXPECT_EQ(bytes(mModel.statusChanged()), (Bytes{0x21, 0x00}));
}

TEST_F(IdsReadModelTest, statusChanged_Should_FlagOperationalState)
{
    PumpTherapySnapshot pump = readyPump();
    pump.operationalState = OperationalState::PRIMING;
    (void)mModel.onTherapySnapshot(pump);
    EXPECT_EQ(bytes(mModel.statusChanged()), (Bytes{0x02, 0x00}));
}

TEST_F(IdsReadModelTest, annunciation_Should_BeEmpty_When_NothingIsActive)
{
    EXPECT_EQ(bytes(mModel.annunciation()), (Bytes{0x00}));
}

TEST_F(IdsReadModelTest, annunciation_Should_ShowMostSeriousUntilAcknowledged)
{
    // arrange
    mModel.setFirstAnnunciationId(0x1234);
    PumpTherapySnapshot pump = readyPump();
    pump.annunciations.updateAnnunciation(AnnunciationType::BATTERY_LOW, false);
    (void)mModel.onTherapySnapshot(pump);

    // act and assert: the occlusion takes over
    pump.annunciations.updateAnnunciation(AnnunciationType::OCCLUSION_DETECTED, false);
    EXPECT_EQ(mModel.onTherapySnapshot(pump), IdsReadModel::ANNUNCIATION | IdsReadModel::STATUS_CHANGED);
    EXPECT_EQ(bytes(mModel.annunciation()), (Bytes{0x01, 0x35, 0x12, 0x3C, 0x00, 0x33}));

    // act and assert: a less serious one does not
    pump.annunciations.updateAnnunciation(AnnunciationType::TBR_OVER, false);
    EXPECT_EQ(mModel.onTherapySnapshot(pump), 0U);

    // act and assert: acknowledging shows the next one, with its own ID
    (void)pump.annunciations.acknowledgeAnnunciation(AnnunciationType::OCCLUSION_DETECTED);
    (void)mModel.onTherapySnapshot(pump);
    EXPECT_EQ(bytes(mModel.annunciation()), (Bytes{0x01, 0x34, 0x12, 0xC3, 0x00, 0x33}));
    EXPECT_EQ(mModel.annunciationIdsUsed(), 3U);
}

TEST_F(IdsReadModelTest, annunciation_Should_StayAcknowledged_When_RaisedAgainWhileActive)
{
    PumpTherapySnapshot pump = readyPump();
    pump.annunciations.updateAnnunciation(AnnunciationType::OCCLUSION_DETECTED, false);
    (void)pump.annunciations.acknowledgeAnnunciation(AnnunciationType::OCCLUSION_DETECTED);
    (void)mModel.onTherapySnapshot(pump);
    pump.annunciations.updateAnnunciation(AnnunciationType::OCCLUSION_DETECTED, false);
    EXPECT_EQ(mModel.onTherapySnapshot(pump), 0U);
    EXPECT_EQ(bytes(mModel.annunciation()), (Bytes{0x00}));
}

TEST_F(IdsReadModelTest, annunciation_Should_GetNewId_When_CauseReturns)
{
    PumpTherapySnapshot pump = readyPump();
    pump.annunciations.updateAnnunciation(AnnunciationType::BATTERY_LOW, false);
    (void)mModel.onTherapySnapshot(pump);
    const Bytes first = bytes(mModel.annunciation());
    pump.annunciations.updateAnnunciation(AnnunciationType::BATTERY_LOW, true);
    (void)mModel.onTherapySnapshot(pump);
    EXPECT_EQ(bytes(mModel.annunciation()), (Bytes{0x00}));
    pump.annunciations.updateAnnunciation(AnnunciationType::BATTERY_LOW, false);
    (void)mModel.onTherapySnapshot(pump);
    EXPECT_NE(bytes(mModel.annunciation()), first);
}

TEST_F(IdsReadModelTest, features_Should_ClaimWhatThePumpCanDo)
{
    Bytes expected{0xFF, 0xFF, 0x00};
    addSFloat(expected, 100.0f);
    expected.insert(expected.end(), {0x26, 0x04, 0x00}); // Basal, absolute TBR, fast bolus, activation type
    EXPECT_EQ(bytes(IdsReadModel::features()), expected);
}

TEST_F(IdsReadModelTest, featuresWithFlags_Should_EncodeExplicit24BitFlags)
{
    Bytes expected{0xFF, 0xFF, 0x00};
    addSFloat(expected, 100.0f);
    expected.insert(expected.end(), {0x27, 0x04, 0x01});
    EXPECT_EQ(bytes(IdsReadModel::featuresWithFlags(0x010427U)), expected);
}

TEST_F(IdsReadModelTest, activeBasal_Should_SendScheduledRate)
{
    Bytes expected{0x6A, 0x03, 0x00, 0x01};
    addSFloat(expected, 0.8f);
    EXPECT_EQ(ask({0x65, 0x03}), expected);
}

TEST_F(IdsReadModelTest, activeBasal_Should_AddTempBasalWithRemainingTime)
{
    // arrange: 60 minutes, 20.5 minutes ago
    PumpTherapySnapshot pump = readyPump();
    pump.effectiveBasalRateUph = 1.5f;
    pump.activeTbr = TempBasalRate{true, 1.5f, NOW - 1230, NOW - 1230 + 3600};
    (void)mModel.onTherapySnapshot(pump);

    // assert
    Bytes expected{0x6A, 0x03, 0x01, 0x01};
    addSFloat(expected, 0.8f);
    expected.push_back(0x33);
    addSFloat(expected, 1.5f);
    expected.insert(expected.end(), {60, 0, 40, 0});
    EXPECT_EQ(ask({0x65, 0x03}), expected);
    EXPECT_EQ(ask({0x65, 0x03}, NOW + 3600)[2], 0x00) << "an expired TBR is not running";
}

TEST_F(IdsReadModelTest, activeBasal_Should_BeNotApplicable_When_DeliveryIsBlocked)
{
    PumpTherapySnapshot pump = readyPump();
    pump.deliveryReady = false;
    (void)mModel.onTherapySnapshot(pump);
    EXPECT_EQ(ask({0x65, 0x03}), (Bytes{0x03, 0x03, 0x65, 0x03, 0x74}));
}

TEST_F(IdsReadModelTest, activeBasal_Should_BeNotApplicable_When_NoTemplateIsActive)
{
    PumpTherapySnapshot pump = readyPump();
    pump.activeBasalTemplate = 0U;
    (void)mModel.onTherapySnapshot(pump);
    EXPECT_EQ(ask({0x65, 0x03}), (Bytes{0x03, 0x03, 0x65, 0x03, 0x74}));
}

TEST_F(IdsReadModelTest, activeBasal_Should_FlagTemplateSwitchEvenIfRatesMatch)
{
    auto pump = readyPump();
    pump.activeBasalTemplate = 3U;
    EXPECT_EQ(mModel.onTherapySnapshot(pump), IdsReadModel::STATUS_CHANGED);
    EXPECT_EQ(bytes(mModel.statusChanged()), (Bytes{0x20, 0x00}));
    Bytes expected{0x6A, 0x03, 0, 3};
    addSFloat(expected, 0.8f);
    EXPECT_EQ(ask({0x65, 0x03}), expected);
}

TEST_F(IdsReadModelTest, statusReader_Should_NotInventTotals_When_PumpHasNotReportedYet)
{
    IdsReadModel fresh;
    const Bytes daily{0x95, 0x03};
    const Bytes delivered{0xC0, 0x03};
    EXPECT_EQ(bytes(fresh.handleStatusReader(daily.data(), daily.size(), NOW)), (Bytes{0x03, 0x03, 0x95, 0x03, 0x72}));
    EXPECT_EQ(bytes(fresh.handleStatusReader(delivered.data(), delivered.size(), NOW)),
              (Bytes{0x03, 0x03, 0xC0, 0x03, 0x72}));
}

TEST_F(IdsReadModelTest, statusReader_Should_ReportTotalDailyInsulin)
{
    // Arrange
    PumpTherapySnapshot pump = readyPump();
    pump.today = InsulinTotals{4.5f, 12.25f};
    (void)mModel.onTherapySnapshot(pump);

    // Act
    const Bytes answer = ask({0x95, 0x03});

    // Assert
    Bytes expected{0x9A, 0x03};
    addSFloat(expected, 4.5f);
    addSFloat(expected, 12.25f);
    addSFloat(expected, 16.75f);
    EXPECT_EQ(answer, expected);
    EXPECT_EQ(bytes(mModel.statusChanged()), (Bytes{0x10, 0x00}));
}

TEST_F(IdsReadModelTest, statusReader_Should_NotReportTotals_That_CanBeTooLow)
{
    // Arrange
    PumpTherapySnapshot pump = readyPump();
    pump.todayValid = false;

    // Act and assert: only today is incomplete
    EXPECT_NE(mModel.onTherapySnapshot(pump) & IdsReadModel::STATUS_CHANGED, 0U);
    EXPECT_EQ(ask({0x95, 0x03}), (Bytes{0x03, 0x03, 0x95, 0x03, 0x72}));
    EXPECT_EQ(ask({0xC0, 0x03}).size(), 10U);

    // Act and assert: the whole history is missing
    pump.deliveredValid = false;
    (void)mModel.onTherapySnapshot(pump);
    EXPECT_EQ(ask({0xC0, 0x03}), (Bytes{0x03, 0x03, 0xC0, 0x03, 0x72}));

    // Act and assert: recovered
    (void)mModel.onTherapySnapshot(readyPump());
    EXPECT_EQ(ask({0x95, 0x03}), (Bytes{0x9A, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}));
}

TEST_F(IdsReadModelTest, statusReader_Should_ReportDeliveredInsulin_WithRollover)
{
    // Arrange
    PumpTherapySnapshot pump = readyPump();
    pump.delivered = InsulinTotals{1234.5f, 80001.0f};
    (void)mModel.onTherapySnapshot(pump);

    // Act and assert: 123450 and 100, both times 10^-2
    EXPECT_EQ(ask({0xC0, 0x03}), (Bytes{0xCF, 0x03, 0x3A, 0xE2, 0x01, 0xFE, 0x64, 0x00, 0x00, 0xFE}));
    EXPECT_EQ(bytes(mModel.statusChanged()), (Bytes{0x10, 0x00}));
}

TEST_F(IdsReadModelTest, statusReader_Should_RefuseUnsupportedProcedures)
{
    EXPECT_EQ(ask({0xA6, 0x03}), (Bytes{0x03, 0x03, 0xA6, 0x03, 0x70})); // Counter
    EXPECT_EQ(ask({0xFF, 0xFF}), (Bytes{0x03, 0x03, 0xFF, 0xFF, 0x70}));
}

TEST_F(IdsReadModelTest, statusReader_Should_RefuseWrongOperands)
{
    const std::vector<Bytes> requests = {
        {0x0C, 0x03},                   // Reset without flags
        {0x0C, 0x03, 0x01},             // Half the flags
        {0x0C, 0x03, 0x01, 0x00, 0x00}, // Too long
        {0x0C, 0x03, 0x01, 0x01},       // Reserved flag
        {0x65, 0x03, 0x00},             // Operand where none belongs
        {0x95, 0x03, 0x00},
        {0xC0, 0x03, 0x00},
    };
    PumpTherapySnapshot pump = readyPump();
    pump.reservoirLevelUnits = 1.0f;
    (void)mModel.onTherapySnapshot(pump);
    for (const Bytes &request : requests)
    {
        EXPECT_EQ(ask(request), (Bytes{0x03, 0x03, request[0], request[1], 0x71}));
    }
    EXPECT_EQ(bytes(mModel.statusChanged()), (Bytes{0x04, 0x00})) << "a refused reset changes nothing";
}

TEST_F(IdsReadModelTest, statusReader_Should_IgnoreRequestWithoutOpCode)
{
    const uint8_t half = 0x0C;
    EXPECT_EQ(mModel.handleStatusReader(&half, 1U, NOW).length, 0U);
    EXPECT_EQ(mModel.handleStatusReader(nullptr, 2U, NOW).length, 0U);
}

TEST(IdsPacketTest, add_Should_NeverWritePastTheEnd)
{
    IdsPacket packet{};
    for (size_t i = 0U; i < IdsPacket::MAX_LENGTH - 1U; ++i)
    {
        packet.add8(1U);
    }
    packet.add16(0x0202);
    EXPECT_EQ(packet.length, IdsPacket::MAX_LENGTH - 1U);
    packet.add8(1U);
    packet.add8(1U);
    EXPECT_EQ(packet.length, IdsPacket::MAX_LENGTH);
}

TEST_F(IdsReadModelTest, activeBolusIds_Should_ListTheRunningBolus)
{
    // Act and assert: none
    EXPECT_EQ(ask({0x30, 0x03}), (Bytes{0x3F, 0x03, 0x00}));

    // Act
    PumpTherapySnapshot pump = readyPump();
    pump.activeBolusId = 0x1234U;
    (void)mModel.onTherapySnapshot(pump);

    // Assert
    EXPECT_EQ(ask({0x30, 0x03}), (Bytes{0x3F, 0x03, 0x01, 0x34, 0x12}));
    EXPECT_EQ(bytes(mModel.statusChanged()), (Bytes{0x40, 0x00}));
    EXPECT_EQ(ask({0x30, 0x03, 0x00}), (Bytes{0x03, 0x03, 0x30, 0x03, 0x71}));

    // Act and assert: unknown until the pump has reported
    IdsReadModel fresh;
    const Bytes request{0x30, 0x03};
    EXPECT_EQ(bytes(fresh.handleStatusReader(request.data(), request.size(), NOW)),
              (Bytes{0x03, 0x03, 0x30, 0x03, 0x72}));
}

TEST_F(IdsReadModelTest, activeBolus_Should_ShowProgrammedRemainingAndDelivered)
{
    // Arrange: 0.5 U of 2 U delivered
    PumpTherapySnapshot pump = readyPump();
    pump.activeBolusId = 0x1234U;
    pump.activeBolus = ActiveBolus{2.0f, RequestSource::PHONE, BolusActivationType::COMMANDED};
    (void)mModel.onTherapySnapshot(pump);
    BolusProgressUpdate progress{};
    progress.bolusId = 0x1234U;
    progress.deliveredAmount = 0.5f;
    mModel.onBolusProgress(progress);

    // Act and assert
    const std::vector<std::pair<uint8_t, float>> selections = {{0x0F, 2.0f}, {0x33, 1.5f}, {0x3C, 0.5f}};
    for (const auto &[selection, units] : selections)
    {
        Bytes expected{0x59, 0x03, 0x04, 0x34, 0x12, 0x33};
        addSFloat(expected, units);
        expected.insert(expected.end(), {0, 0, 0, 0, 0x5A});
        EXPECT_EQ(ask({0x56, 0x03, 0x34, 0x12, selection}), expected);
    }
}

TEST_F(IdsReadModelTest, activeBolus_Should_NotUseProgressOfAnotherDose)
{
    // Arrange
    PumpTherapySnapshot pump = readyPump();
    pump.activeBolusId = 8U;
    pump.activeBolus = ActiveBolus{2.0f, RequestSource::PHONE, BolusActivationType::MANUAL};
    (void)mModel.onTherapySnapshot(pump);
    BolusProgressUpdate progress{};
    progress.bolusId = 7U;
    progress.deliveredAmount = 1.0f;

    // Act: an earlier bolus, then a basal dose
    mModel.onBolusProgress(progress);
    progress.bolusId = 0U;
    mModel.onBolusProgress(progress);

    // Assert
    Bytes expected{0x59, 0x03, 0x04, 0x08, 0x00, 0x33};
    addSFloat(expected, 0.0f);
    expected.insert(expected.end(), {0, 0, 0, 0, 0x33});
    EXPECT_EQ(ask({0x56, 0x03, 0x08, 0x00, 0x3C}), expected);
}

TEST_F(IdsReadModelTest, activeBolus_Should_BeRefused_When_UnknownOrWrong)
{
    EXPECT_EQ(ask({0x56, 0x03, 0x01, 0x00, 0x0F}), (Bytes{0x03, 0x03, 0x56, 0x03, 0x74}));
    EXPECT_EQ(ask({0x56, 0x03, 0x00, 0x00, 0x0F}), (Bytes{0x03, 0x03, 0x56, 0x03, 0x74}));
    EXPECT_EQ(ask({0x56, 0x03, 0x01, 0x00, 0x10}), (Bytes{0x03, 0x03, 0x56, 0x03, 0x71}));
    EXPECT_EQ(ask({0x56, 0x03, 0x01, 0x00}), (Bytes{0x03, 0x03, 0x56, 0x03, 0x71}));
}

TEST_F(IdsReadModelTest, snoozedAlarm_Should_ReportSnoozedAndReturnToPending)
{
    // Arrange
    PumpTherapySnapshot pump = readyPump();
    pump.annunciations.updateAnnunciation(AnnunciationType::OCCLUSION_DETECTED, false);
    (void)mModel.onTherapySnapshot(pump);
    const Bytes pending{0x01, 0x00, 0x00, 0x3C, 0x00, 0x33};
    const Bytes snoozed{0x01, 0x00, 0x00, 0x3C, 0x00, 0x3C};
    EXPECT_EQ(bytes(mModel.annunciation()), pending);

    // Act and assert
    (void)pump.annunciations.setAnnunciationSnoozed(AnnunciationType::OCCLUSION_DETECTED, true);
    EXPECT_EQ(mModel.onTherapySnapshot(pump), IdsReadModel::ANNUNCIATION | IdsReadModel::STATUS_CHANGED);
    EXPECT_EQ(bytes(mModel.annunciation()), snoozed);
    EXPECT_EQ(mModel.onTherapySnapshot(pump), 0U);

    (void)pump.annunciations.setAnnunciationSnoozed(AnnunciationType::OCCLUSION_DETECTED, false);
    EXPECT_EQ(mModel.onTherapySnapshot(pump), IdsReadModel::ANNUNCIATION | IdsReadModel::STATUS_CHANGED);
    EXPECT_EQ(bytes(mModel.annunciation()), pending);
}

TEST_F(IdsReadModelTest, snoozedAlarm_Should_NotHideAnotherOne)
{
    PumpTherapySnapshot pump = readyPump();
    pump.annunciations.updateAnnunciation(AnnunciationType::OCCLUSION_DETECTED, false);
    (void)pump.annunciations.setAnnunciationSnoozed(AnnunciationType::OCCLUSION_DETECTED, true);
    pump.annunciations.updateAnnunciation(AnnunciationType::BATTERY_LOW, false);
    (void)mModel.onTherapySnapshot(pump);
    EXPECT_EQ(bytes(mModel.annunciation()), (Bytes{0x01, 0x01, 0x00, 0xC3, 0x00, 0x33}));

    (void)pump.annunciations.acknowledgeAnnunciation(AnnunciationType::BATTERY_LOW);
    (void)mModel.onTherapySnapshot(pump);
    EXPECT_EQ(bytes(mModel.annunciation()), (Bytes{0x01, 0x00, 0x00, 0x3C, 0x00, 0x3C}));

    // The same alarm again, after its cause was gone, is a new one
    pump.annunciations.updateAnnunciation(AnnunciationType::OCCLUSION_DETECTED, true);
    pump.annunciations.updateAnnunciation(AnnunciationType::OCCLUSION_DETECTED, false);
    (void)mModel.onTherapySnapshot(pump);
    EXPECT_EQ(bytes(mModel.annunciation()), (Bytes{0x01, 0x02, 0x00, 0x3C, 0x00, 0x33}));
}

TEST_F(IdsReadModelTest, staleTherapySnapshot_Should_NotOverwriteNewerAlarm)
{
    // Arrange — newer snapshot (seq 10) raises BATTERY_EMPTY
    PumpTherapySnapshot newer = readyPump();
    newer.snapshotSequence = 10U;
    newer.annunciations.updateAnnunciation(AnnunciationType::BATTERY_EMPTY, false);
    ASSERT_NE(mModel.onTherapySnapshot(newer), 0U);
    const Bytes expected = bytes(mModel.annunciation());

    // Act — older snapshot (seq 9) arrives late without the alarm
    PumpTherapySnapshot stale = readyPump();
    stale.snapshotSequence = 9U;
    EXPECT_EQ(mModel.onTherapySnapshot(stale), 0U);

    // Assert — BATTERY_EMPTY is preserved
    EXPECT_EQ(bytes(mModel.annunciation()), expected);
}

TEST(IdsHistoryFlagTest, statusChanged_Should_TellThePhone_When_TheHistoryGrew)
{
    // Arrange
    IdsReadModel model;
    PumpTherapySnapshot snapshot{};
    (void)model.onTherapySnapshot(snapshot);
    const uint8_t before = model.statusChanged().data[0];

    // Act
    snapshot.nextHistorySequence = 1U;
    const uint8_t changed = model.onTherapySnapshot(snapshot);

    // Assert
    EXPECT_EQ(before & 0x80U, 0U);
    EXPECT_EQ(model.statusChanged().data[0], before | 0x80U);
    EXPECT_EQ(changed, IdsReadModel::STATUS_CHANGED);
}
