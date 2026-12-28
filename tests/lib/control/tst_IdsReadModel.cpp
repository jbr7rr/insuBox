#include "IdsReadModel.h"

#include <gtest/gtest.h>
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
        pump.calibrated = true;
        pump.scheduledBasalRateUph = 0.8f;
        pump.effectiveBasalRateUph = 0.8f;
        return pump;
    }

    PumpStatus readyDevice()
    {
        PumpStatus status{};
        status.therapyControlState = TherapyControlState::RUN;
        status.operationalState = OperationalState::READY;
        return status;
    }
} // namespace

class IdsReadModelTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        (void)mModel.onPumpStatus(readyDevice());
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

TEST_F(IdsReadModelTest, status_Should_BeStop_When_AnythingBlocksDelivery)
{
    const std::vector<void (*)(PumpTherapySnapshot &)> blockers = {
        [](PumpTherapySnapshot &pump) { pump.faultLockout = true; },
        [](PumpTherapySnapshot &pump) { pump.clockJumpLatched = true; },
        [](PumpTherapySnapshot &pump) { pump.usbConnected = true; },
        [](PumpTherapySnapshot &pump) { pump.primed = false; },
        [](PumpTherapySnapshot &pump) { pump.calibrated = false; },
        [](PumpTherapySnapshot &pump) { pump.reservoirAttached = false; },
    };
    for (const auto &block : blockers)
    {
        // arrange
        PumpTherapySnapshot pump = readyPump();
        block(pump);

        // act and assert, although the motor reports that it is ready
        (void)mModel.onTherapySnapshot(pump);
        EXPECT_EQ(therapyState(), STOP);
        (void)mModel.onTherapySnapshot(readyPump());
        EXPECT_EQ(therapyState(), RUN);
    }
}

TEST_F(IdsReadModelTest, status_Should_BeStop_When_MotorIsNotReady)
{
    PumpStatus device{};
    device.therapyControlState = TherapyControlState::STOP;
    (void)mModel.onPumpStatus(device);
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
    EXPECT_EQ(bytes(mModel.status()), (Bytes{STOP, 0x96, 0xFF, 0x07, 0x00}));
}

TEST_F(IdsReadModelTest, updates_Should_ReportNothing_When_NothingChanged)
{
    EXPECT_EQ(mModel.onPumpStatus(readyDevice()), 0U);
    EXPECT_EQ(mModel.onTherapySnapshot(readyPump()), 0U);
    EXPECT_EQ(mModel.onPumpStatus(PumpStatus{}), 0U);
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
    pump.clockJumpLatched = true;
    (void)mModel.onTherapySnapshot(pump);
    EXPECT_EQ(bytes(mModel.statusChanged()), (Bytes{0x21, 0x00}));
}

TEST_F(IdsReadModelTest, statusChanged_Should_FlagOperationalState)
{
    PumpStatus device{};
    device.operationalState = OperationalState::PRIMING;
    (void)mModel.onPumpStatus(device);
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
    (void)mModel.onAnnunciation(AnnunciationType::BATTERY_LOW, false);

    // act and assert: the occlusion takes over
    EXPECT_EQ(mModel.onAnnunciation(AnnunciationType::OCCLUSION_DETECTED, false),
              IdsReadModel::ANNUNCIATION | IdsReadModel::STATUS_CHANGED);
    EXPECT_EQ(bytes(mModel.annunciation()), (Bytes{0x01, 0x35, 0x12, 0x3C, 0x00, 0x33}));

    // act and assert: a less serious one does not
    EXPECT_EQ(mModel.onAnnunciation(AnnunciationType::TBR_OVER, false), 0U);

    // act and assert: acknowledging shows the next one, with its own ID
    (void)mModel.onAcknowledge(AnnunciationType::OCCLUSION_DETECTED);
    EXPECT_EQ(bytes(mModel.annunciation()), (Bytes{0x01, 0x34, 0x12, 0xC3, 0x00, 0x33}));
    EXPECT_EQ(mModel.annunciationIdsUsed(), 3U);
}

TEST_F(IdsReadModelTest, annunciation_Should_StayAcknowledged_When_RaisedAgainWhileActive)
{
    (void)mModel.onAnnunciation(AnnunciationType::OCCLUSION_DETECTED, false);
    (void)mModel.onAcknowledge(AnnunciationType::OCCLUSION_DETECTED);
    EXPECT_EQ(mModel.onAnnunciation(AnnunciationType::OCCLUSION_DETECTED, false), 0U);
    EXPECT_EQ(bytes(mModel.annunciation()), (Bytes{0x00}));
}

TEST_F(IdsReadModelTest, annunciation_Should_GetNewId_When_CauseReturns)
{
    (void)mModel.onAnnunciation(AnnunciationType::BATTERY_LOW, false);
    const Bytes first = bytes(mModel.annunciation());
    (void)mModel.onAnnunciation(AnnunciationType::BATTERY_LOW, true);
    EXPECT_EQ(bytes(mModel.annunciation()), (Bytes{0x00}));
    (void)mModel.onAnnunciation(AnnunciationType::BATTERY_LOW, false);
    EXPECT_NE(bytes(mModel.annunciation()), first);
}

TEST_F(IdsReadModelTest, features_Should_ClaimBasalAndAbsoluteTbrOnly)
{
    Bytes expected{0xFF, 0xFF, 0x00};
    addSFloat(expected, 100.0f);
    expected.insert(expected.end(), {0x06, 0x00, 0x00});
    EXPECT_EQ(bytes(IdsReadModel::features()), expected);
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
    pump.faultLockout = true;
    (void)mModel.onTherapySnapshot(pump);
    EXPECT_EQ(ask({0x65, 0x03}), (Bytes{0x03, 0x03, 0x65, 0x03, 0x74}));
}

TEST_F(IdsReadModelTest, statusReader_Should_NotInventADailyTotal)
{
    EXPECT_EQ(ask({0x95, 0x03}), (Bytes{0x03, 0x03, 0x95, 0x03, 0x72}));
}

TEST_F(IdsReadModelTest, statusReader_Should_RefuseUnsupportedProcedures)
{
    EXPECT_EQ(ask({0x30, 0x03}), (Bytes{0x03, 0x03, 0x30, 0x03, 0x70})); // Active bolus IDs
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
