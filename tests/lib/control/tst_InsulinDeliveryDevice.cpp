#include "AnnunciationIds.h"
#include "IdsReadModel.h"
#include "bt_ids.h"
#include "fakes.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <gtest/gtest.h>
#include <vector>
#include <zephyr/bluetooth/att.h>

// Fakes of the Zephyr calls, with the reference counting of bt_gatt_indicate() in v4.5.0.
namespace
{
    struct Sent
    {
        struct bt_gatt_indicate_params *params;
        bool toOnePhone;
        std::vector<uint8_t> data;
    };

    std::array<struct bt_gatt_attr, 9> sAttrs{};
    std::vector<Sent> sSent;
    int sIndicateError = 0;
    int sNotifyError = 0;
    int sNotifySuccesses = 0; // Before the error
    bool sSubscribed = true;
    std::vector<std::vector<uint8_t>> sNotified;
    int sAttempts = 0;
    int sConnRefs = 0;
    int sPhone = 0;

    struct bt_conn *phone()
    {
        return reinterpret_cast<struct bt_conn *>(&sPhone);
    }

    void confirmAll()
    {
        std::vector<Sent> sent;
        sent.swap(sSent);
        for (const Sent &item : sent)
        {
            if (item.params->func != nullptr)
            {
                item.params->func(phone(), item.params, 0U);
            }
            item.params->_ref = 0U;
            item.params->destroy(item.params);
        }
    }

    const std::vector<uint8_t> BOLUS = {0x4B, 0x11, 0x00, 0x33, 0x0F, 0xF0, 0, 0, 0, 0}; // 1.5 U
    const std::vector<uint8_t> CANCEL_TBR = {0x11, 0x11};

    void runWork()
    {
        k_msleep(20);
    }
} // namespace

extern "C" {
int bt_gatt_indicate(struct bt_conn *conn, struct bt_gatt_indicate_params *params)
{
    ++sAttempts;
    params->_ref = (conn != nullptr) ? 1U : 0U;
    if (sIndicateError != 0)
    {
        return sIndicateError;
    }
    params->_ref = 1U;
    const auto *data = static_cast<const uint8_t *>(params->data);
    sSent.push_back({params, conn != nullptr, {data, data + params->len}});
    return 0;
}

struct bt_conn *bt_conn_ref(struct bt_conn *conn)
{
    ++sConnRefs;
    return conn;
}

void bt_conn_unref(struct bt_conn *)
{
    --sConnRefs;
}

bool bt_gatt_is_subscribed(struct bt_conn *, const struct bt_gatt_attr *, uint16_t)
{
    return sSubscribed;
}

int bt_gatt_notify_cb(struct bt_conn *, struct bt_gatt_notify_params *params)
{
    if (sNotifyError == 0 || sNotifySuccesses > 0)
    {
        sNotifySuccesses -= (sNotifyError == 0) ? 0 : 1;
        const auto *data = static_cast<const uint8_t *>(params->data);
        sNotified.push_back({data, data + params->len});
        if (params->func != nullptr)
        {
            params->func(phone(), params->user_data);
        }
        return 0;
    }
    return sNotifyError;
}

struct bt_gatt_attr *bt_gatt_find_by_uuid(const struct bt_gatt_attr *, uint16_t, const struct bt_uuid *uuid)
{
    return &sAttrs[BT_UUID_16(uuid)->val % sAttrs.size()];
}

ssize_t bt_gatt_attr_read(struct bt_conn *, const struct bt_gatt_attr *, void *, uint16_t, uint16_t, const void *,
                          uint16_t length)
{
    return length;
}
}

void resetFakeGattNotify(int error, int successesBeforeError)
{
    sNotifyError = error;
    sNotifySuccesses = successesBeforeError;
    sNotified.clear();
}

const std::vector<std::vector<uint8_t>> &fakeGattNotifications()
{
    return sNotified;
}

void bt_ids::init(InsulinDeliveryDevice &) {}

const bt_gatt_service_static &bt_ids::getService()
{
    static const bt_gatt_service_static service{sAttrs.data(), sAttrs.size()};
    return service;
}

using TestDevice = InsulinDeliveryDevice;

class InsulinDeliveryDeviceTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        gSettings = {};
        sIndicateError = 0;
        sNotifyError = 0;
        sSubscribed = true;
        sNotified.clear();
        mDevice.init(mDispatcher);
        mDispatcher.subscribe<BolusRequest>([this](const BolusRequest &request) { mBoluses.push_back(request); });
        runWork();
        confirmAll();
        runWork();
        sSent.clear();
        sAttempts = 0;
        sConnRefs = 0;
    }

    void TearDown() override
    {
        sIndicateError = 0;
        gSettings.saveError = 0;
        for (const BolusRequest &bolus : mBoluses)
        {
            answerBolus(bolus, SafetyRejectReason::CANCELED); // The state of the device outlives the test
        }
        k_msleep(150);
        confirmAll();
        mDevice.onTherapySnapshot(PumpTherapySnapshot{});
        runWork();
        confirmAll();
        runWork();
        confirmAll();
    }

    ssize_t askStatusReader()
    {
        const std::array<uint8_t, 4> reset = {0x0C, 0x03, 0xFF, 0x00};
        return mDevice.onWriteIddStatusReaderControlPoint(phone(), nullptr, reset.data(), reset.size(), 0U, 0U);
    }

    ssize_t command(const std::vector<uint8_t> &data)
    {
        return mDevice.onWriteCommandControlPoint(phone(), nullptr, data.data(), static_cast<uint16_t>(data.size()), 0U,
                                                  0U);
    }

    void answerBolus(const BolusRequest &bolus, SafetyRejectReason reason, uint16_t id = 0U)
    {
        mDevice.onRequestAnswer({bolus.request, RequestKind::BOLUS, reason == SafetyRejectReason::NONE, reason, id});
    }

    /// Ask the status reader and return its response.
    std::vector<uint8_t> read(const std::vector<uint8_t> &request)
    {
        sSent.clear();
        (void)mDevice.onWriteIddStatusReaderControlPoint(phone(), nullptr, request.data(),
                                                         static_cast<uint16_t>(request.size()), 0U, 0U);
        runWork();
        std::vector<uint8_t> response{};
        for (const Sent &sent : sSent)
        {
            response = sent.toOnePhone ? sent.data : response;
        }
        confirmAll();
        runWork();
        confirmAll();
        return response;
    }

    std::vector<BolusRequest> mBoluses;
    EventDispatcher mDispatcher;
    TestDevice mDevice;
};

TEST_F(InsulinDeliveryDeviceTest, statusReader_Should_RefuseSecondRequestUntilConfirmed)
{
    EXPECT_EQ(askStatusReader(), 4);
    runWork();
    EXPECT_EQ(askStatusReader(), BT_GATT_ERR(BT_ATT_ERR_PROCEDURE_IN_PROGRESS));
    confirmAll();
    EXPECT_EQ(sConnRefs, 0);
    EXPECT_EQ(askStatusReader(), 4);
}

TEST_F(InsulinDeliveryDeviceTest, statusReader_Should_AcceptNextRequest_When_PhoneLeft)
{
    for (const int error : {-EINVAL, -ENOTCONN, -EPERM})
    {
        sIndicateError = error;
        EXPECT_EQ(askStatusReader(), 4) << error;
        runWork();
        EXPECT_EQ(sConnRefs, 0) << error;
    }
    sIndicateError = 0;
    EXPECT_EQ(askStatusReader(), 4);
}

TEST_F(InsulinDeliveryDeviceTest, statusReader_Should_AnswerLater_When_NoBufferIsFree)
{
    // arrange
    sIndicateError = -ENOMEM;
    EXPECT_EQ(askStatusReader(), 4);
    runWork();
    EXPECT_TRUE(sSent.empty());

    // act
    sIndicateError = 0;
    k_msleep(150);

    // assert
    ASSERT_EQ(sSent.size(), 1U);
    EXPECT_TRUE(sSent[0].toOnePhone);
    EXPECT_EQ(sSent[0].data, (std::vector<uint8_t>{0x03, 0x03, 0x0C, 0x03, 0x0F}));
    confirmAll();
    EXPECT_EQ(sConnRefs, 0);
}

TEST_F(InsulinDeliveryDeviceTest, values_Should_RetryTenTimesPerSecond_When_NoBufferIsFree)
{
    // act: the alarm and its changed flag
    sIndicateError = -ENOMEM;
    PumpTherapySnapshot snap{};
    snap.annunciations.updateAnnunciation(AnnunciationType::BATTERY_LOW, false);
    mDevice.onTherapySnapshot(snap);
    k_msleep(550);

    // assert
    EXPECT_GE(sAttempts, 2 * 3);
    EXPECT_LE(sAttempts, 2 * 7);
    sIndicateError = 0;
    k_msleep(150);
    EXPECT_EQ(sSent.size(), 2U);
}

TEST_F(InsulinDeliveryDeviceTest, saving_Should_NotFollowTheFastRetry_When_StorageAndBuffersBothFail)
{
    // Arrange: enough alarms to need the next block of IDs
    gSettings.saveError = -EIO;
    sIndicateError = -ENOMEM;
    const int savesBefore = gSettings.saves;
    PumpTherapySnapshot snap{};

    // Act
    for (uint16_t i = 0U; i < AnnunciationIds::BLOCK; ++i)
    {
        snap.annunciations.updateAnnunciation(AnnunciationType::BATTERY_LOW, false);
        snap.annunciations.updateAnnunciation(AnnunciationType::BATTERY_LOW, true);
    }
    snap.annunciations.updateAnnunciation(AnnunciationType::BATTERY_LOW, false);
    mDevice.onTherapySnapshot(snap);
    k_msleep(1000);
    const int savesInFirstSecond = gSettings.saves - savesBefore;
    k_msleep(10000);

    // Assert
    EXPECT_GE(sAttempts, 10);
    EXPECT_EQ(savesInFirstSecond, 1);
    EXPECT_EQ(gSettings.saves - savesBefore, 2);
}

TEST_F(InsulinDeliveryDeviceTest, alarm_Should_ReachPhone_When_StorageFails)
{
    gSettings.saveError = -EIO;
    mDevice.init(mDispatcher);
    PumpTherapySnapshot snap{};
    snap.annunciations.updateAnnunciation(AnnunciationType::BATTERY_LOW, false);
    mDevice.onTherapySnapshot(snap);
    runWork();
    ASSERT_EQ(sSent.size(), 2U);
    EXPECT_EQ(sSent[0].data[0], 0x01);
}

TEST_F(InsulinDeliveryDeviceTest, command_Should_WaitForThePump_And_BlockOtherRequests)
{
    // Arrange
    std::vector<BolusRequest> requests;
    mDispatcher.subscribe<BolusRequest>([&](const BolusRequest &request) { requests.push_back(request); });

    // Act: 1.5 U
    EXPECT_EQ(command(BOLUS), static_cast<ssize_t>(BOLUS.size()));
    runWork();

    // Assert
    ASSERT_EQ(requests.size(), 1U);
    EXPECT_FLOAT_EQ(requests[0].amount, 1.5f);
    EXPECT_TRUE(sSent.empty());
    EXPECT_EQ(askStatusReader(), BT_GATT_ERR(BT_ATT_ERR_PROCEDURE_IN_PROGRESS));
    EXPECT_EQ(command(CANCEL_TBR), BT_GATT_ERR(BT_ATT_ERR_PROCEDURE_IN_PROGRESS));

    mDevice.onRequestAnswer({requests[0].request, RequestKind::BOLUS, true, SafetyRejectReason::NONE, 0x1234});
    runWork();
    ASSERT_EQ(sSent.size(), 1U);
    EXPECT_EQ(sSent[0].data, (std::vector<uint8_t>{0x77, 0x11, 0x34, 0x12}));
    EXPECT_EQ(askStatusReader(), BT_GATT_ERR(BT_ATT_ERR_PROCEDURE_IN_PROGRESS));
    confirmAll();
    EXPECT_EQ(sConnRefs, 0);
    EXPECT_EQ(askStatusReader(), 4);
}

TEST_F(InsulinDeliveryDeviceTest, command_Should_AllowAnAnswerWithinTheCall)
{
    // Arrange: stop is answered before the write returns
    mDispatcher.subscribe<StopTherapy>(
        [this](const StopTherapy &stop) { mDevice.onRequestAnswer({stop.request, RequestKind::STOP_THERAPY, true}); });

    // Act
    EXPECT_EQ(command({0x5A, 0x0F, 0x33}), 3);
    runWork();

    // Assert
    ASSERT_EQ(sSent.size(), 1U);
    EXPECT_EQ(sSent[0].data, (std::vector<uint8_t>{0x55, 0x0F, 0x5A, 0x0F, 0x0F}));
}

TEST_F(InsulinDeliveryDeviceTest, resetStatus_Should_IndicateStatusChangedBeforeResponse_When_FlagsClear)
{
    // Arrange: raise a status-changed flag and drain the initial indications
    PumpTherapySnapshot snap{};
    snap.annunciations.updateAnnunciation(AnnunciationType::BATTERY_LOW, false);
    mDevice.onTherapySnapshot(snap);
    runWork();
    confirmAll();
    runWork();
    sSent.clear();

    // Act: Reset Status clears the status-changed bits
    EXPECT_EQ(askStatusReader(), 4);
    runWork();

    // Assert: IDD Status Changed (cleared to 0x0000) arrives before the Reader CP response
    ASSERT_EQ(sSent.size(), 2U);
    EXPECT_FALSE(sSent[0].toOnePhone);
    EXPECT_EQ(sSent[0].data, (std::vector<uint8_t>{0x00, 0x00}));
    EXPECT_TRUE(sSent[1].toOnePhone);
    EXPECT_EQ(sSent[1].data, (std::vector<uint8_t>{0x03, 0x03, 0x0C, 0x03, 0x0F}));
    confirmAll();
}

TEST_F(InsulinDeliveryDeviceTest, commandResponse_Should_FollowStatusIndication_When_BothPending)
{
    // Arrange: move from Stop to Run before work runs so IDD Status and Command CP response are both pending
    PumpTherapySnapshot stopped{};
    stopped.therapyControlState = TherapyControlState::STOP;
    mDevice.onTherapySnapshot(stopped);
    runWork();
    confirmAll();
    runWork();
    sSent.clear();

    mDispatcher.subscribe<ResumeTherapy>([this](const ResumeTherapy &resume) {
        PumpTherapySnapshot running{};
        running.deliveryReady = true;
        running.therapyControlState = TherapyControlState::RUN;
        running.operationalState = OperationalState::READY;
        mDevice.onTherapySnapshot(running);
        mDevice.onRequestAnswer({resume.request, RequestKind::RESUME_THERAPY, true});
    });

    // Act
    EXPECT_EQ(command({0x5A, 0x0F, 0x55}), 3);
    runWork();

    // Assert: IDD Status Run (0x55) is indicated before the Command CP response
    ASSERT_GE(sSent.size(), 2U);
    bool sawRunStatus = false;
    for (size_t i = 0U; i + 1U < sSent.size(); ++i)
    {
        if (!sSent[i].toOnePhone && !sSent[i].data.empty() &&
            sSent[i].data[0] == static_cast<uint8_t>(TherapyControlState::RUN))
        {
            sawRunStatus = true;
        }
    }
    EXPECT_TRUE(sawRunStatus);
    EXPECT_TRUE(sSent.back().toOnePhone);
    EXPECT_EQ(sSent.back().data, (std::vector<uint8_t>{0x55, 0x0F, 0x5A, 0x0F, 0x0F}));
    confirmAll();
}

TEST_F(InsulinDeliveryDeviceTest, resetStatus_Should_DeferResponse_When_StatusChangedHitsEnomem)
{
    // Arrange: raise a status-changed flag and drain the initial indications
    PumpTherapySnapshot snap{};
    snap.annunciations.updateAnnunciation(AnnunciationType::BATTERY_LOW, false);
    mDevice.onTherapySnapshot(snap);
    runWork();
    confirmAll();
    runWork();
    sSent.clear();

    // Act: first indication attempt hits -ENOMEM, then buffers free up on retry
    sIndicateError = -ENOMEM;
    EXPECT_EQ(askStatusReader(), 4);
    runWork();
    EXPECT_TRUE(sSent.empty());

    sIndicateError = 0;
    k_msleep(150);

    // Assert: cleared IDD Status Changed arrives before the Reader CP response
    ASSERT_EQ(sSent.size(), 2U);
    EXPECT_FALSE(sSent[0].toOnePhone);
    EXPECT_EQ(sSent[0].data, (std::vector<uint8_t>{0x00, 0x00}));
    EXPECT_TRUE(sSent[1].toOnePhone);
    EXPECT_EQ(sSent[1].data, (std::vector<uint8_t>{0x03, 0x03, 0x0C, 0x03, 0x0F}));
    confirmAll();
}

TEST_F(InsulinDeliveryDeviceTest, lateAnswer_Should_NotReachTheNextPhone)
{
    // Arrange
    RequestId first{};
    mDispatcher.subscribe<BolusRequest>([&](const BolusRequest &request) { first = request.request; });
    (void)command(BOLUS);

    // Act: the phone leaves, comes back and asks something else
    mDevice.onPhoneDisconnected(phone());
    EXPECT_EQ(sConnRefs, 0);
    EXPECT_EQ(command(CANCEL_TBR), 2);
    mDevice.onRequestAnswer({first, RequestKind::BOLUS, true, SafetyRejectReason::NONE, 7U});
    runWork();

    // Assert
    EXPECT_TRUE(sSent.empty());
    mDevice.onPhoneDisconnected(phone());
    EXPECT_EQ(sConnRefs, 0);
}

TEST_F(InsulinDeliveryDeviceTest, command_Should_BePossibleAgain_When_ThePumpNeverAnswers)
{
    // Act and assert
    EXPECT_EQ(command(BOLUS), static_cast<ssize_t>(BOLUS.size()));
    k_msleep(29000);
    EXPECT_EQ(command(CANCEL_TBR), BT_GATT_ERR(BT_ATT_ERR_PROCEDURE_IN_PROGRESS));
    k_msleep(1100);
    EXPECT_EQ(command(CANCEL_TBR), 2);
    mDevice.onPhoneDisconnected(phone());
    EXPECT_EQ(sConnRefs, 0);
}

TEST_F(InsulinDeliveryDeviceTest, basalProfile_Should_BeNotifiedBeforeTheResponse)
{
    // Arrange: 4 blocks need two notifications
    PumpTherapySnapshot pump{};
    BasalProfile profile{};
    profile.segmentCount = 4U;
    for (uint8_t i = 0U; i < 4U; ++i)
    {
        profile.segments[i] = BasalSegment{static_cast<uint16_t>(i * 60U), 1.0f};
    }
    mDevice.onTherapySnapshot(pump);
    runWork();
    confirmAll();
    runWork();
    confirmAll();
    BasalTemplateRead read{};
    ASSERT_TRUE(mDispatcher.subscribe<BasalTemplateRead>([&](const auto &event) { read = event; }));

    // Act: no free buffer at first
    sNotifyError = -ENOMEM;
    EXPECT_EQ(command({0xAA, 0x0F, 0x01}), 3);
    runWork();
    ASSERT_EQ(read.templateNumber, 1U);
    mDevice.onBasalTemplateView(BasalTemplateView{read.request, 1U, true, SafetyRejectReason::NONE, 1U, profile});
    runWork();
    EXPECT_TRUE(sSent.empty());
    sNotifyError = 0;
    k_msleep(150);

    // Assert
    ASSERT_EQ(sNotified.size(), 2U);
    EXPECT_EQ(sNotified[0].size(), 17U);
    EXPECT_EQ(sNotified[1].size(), 9U);
    ASSERT_EQ(sSent.size(), 1U);
    EXPECT_EQ(sSent[0].data, (std::vector<uint8_t>{0x55, 0x0F, 0xAA, 0x0F, 0x0F}));
}

TEST_F(InsulinDeliveryDeviceTest, inactiveBasalProfile_Should_WaitForThePumpAndSendItsDataFirst)
{
    // arrange
    PumpTherapySnapshot pump{};
    pump.configuredBasalTemplates = 0x05U;
    mDevice.onTherapySnapshot(pump);
    runWork();
    confirmAll();
    BasalTemplateRead read{};
    ASSERT_TRUE(mDispatcher.subscribe<BasalTemplateRead>([&](const auto &event) { read = event; }));

    // act
    ASSERT_EQ(command({0xAA, 0x0F, 0x03}), 3);
    runWork();

    // assert: the command holds the procedure until the pump replies and the notification can be sent.
    EXPECT_EQ(read.templateNumber, 3U);
    EXPECT_TRUE(sSent.empty());
    EXPECT_TRUE(sNotified.empty());
    BasalTemplateView view{read.request, 3U, true};
    view.profile.segmentCount = 1U;
    view.profile.segments[0] = {0U, 1.0f};
    sNotifyError = -ENOMEM;
    mDevice.onBasalTemplateView(view);
    runWork();
    EXPECT_TRUE(sSent.empty());
    sNotifyError = 0;
    k_msleep(150);
    ASSERT_EQ(sNotified.size(), 1U);
    EXPECT_EQ(sNotified[0][3], 3U);
    ASSERT_EQ(sSent.size(), 1U);
    EXPECT_EQ(sSent[0].data, (std::vector<uint8_t>{0x55, 0x0F, 0xAA, 0x0F, 0x0F}));
}

TEST_F(InsulinDeliveryDeviceTest, badWrites_Should_BeRefusedAtOnce)
{
    EXPECT_EQ(command({0x11}), BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN));
    EXPECT_EQ(command(std::vector<uint8_t>(18U)), BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN));
    EXPECT_EQ(mDevice.onWriteCommandControlPoint(phone(), nullptr, BOLUS.data(), 4U, 2U, 0U),
              BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET));
    sSubscribed = false;
    EXPECT_EQ(command(BOLUS), BT_GATT_ERR(BT_ATT_ERR_CCC_IMPROPER_CONF));
    EXPECT_EQ(sConnRefs, 0);
}

TEST_F(InsulinDeliveryDeviceTest, snoozedAlarm_Should_BeSentAgain_When_TheTimeIsOver)
{
    // Arrange
    PumpTherapySnapshot snap{};
    snap.annunciations.updateAnnunciation(AnnunciationType::MAX_DELIVERY, false);
    mDevice.onTherapySnapshot(snap);
    runWork();
    confirmAll();
    runWork();
    confirmAll();
    const auto lastStatus = [] {
        for (auto sent = sSent.rbegin(); sent != sSent.rend(); ++sent)
        {
            if (sent->data.size() == 6U)
            {
                return sent->data[5];
            }
        }
        return uint8_t{0U};
    };

    // Act
    (void)snap.annunciations.setAnnunciationSnoozed(AnnunciationType::MAX_DELIVERY, true);
    mDevice.onTherapySnapshot(snap);
    runWork();
    const uint8_t snoozed = lastStatus();
    confirmAll();
    runWork();
    confirmAll();
    (void)snap.annunciations.setAnnunciationSnoozed(AnnunciationType::MAX_DELIVERY, false);
    mDevice.onTherapySnapshot(snap);
    runWork();

    // Assert
    EXPECT_EQ(snoozed, 0x3C);
    EXPECT_EQ(lastStatus(), 0x33);
}

TEST_F(InsulinDeliveryDeviceTest, bolus_Should_NotBeRepeated_While_TheFirstMayStillStart)
{
    // Arrange: the phone leaves before the pump answers
    const std::vector<uint8_t> getIds = {0x30, 0x03};
    const std::vector<uint8_t> getDelivered = {0xC0, 0x03};
    PumpTherapySnapshot pump{};
    pump.deliveredValid = true;
    mDevice.onTherapySnapshot(pump);
    (void)command(BOLUS);
    mDevice.onPhoneDisconnected(phone());
    const auto expectPending = [&]() {
        EXPECT_EQ(read(getIds), (std::vector<uint8_t>{0x03, 0x03, 0x30, 0x03, 0x72}));
        EXPECT_EQ(read(getDelivered), (std::vector<uint8_t>{0x03, 0x03, 0xC0, 0x03, 0x72}));
        (void)command(BOLUS);
        runWork();
        confirmAll();
        EXPECT_EQ(mBoluses.size(), 1U);
    };

    // Act and assert: no answer yet, then accepted but not in a snapshot
    expectPending();
    answerBolus(mBoluses[0], SafetyRejectReason::NONE, 7U);
    mDevice.onTherapySnapshot(pump);
    expectPending();

    pump.activeBolusId = 7U;
    pump.lastBolusId = 7U;
    mDevice.onTherapySnapshot(pump);
    EXPECT_EQ(read(getIds), (std::vector<uint8_t>{0x3F, 0x03, 0x01, 0x07, 0x00}));
    EXPECT_GT(read(getDelivered).size(), 5U); // Longer than an error
}

TEST_F(InsulinDeliveryDeviceTest, bolus_Should_BePossibleAgain_When_ThePumpRefusedTheFirst)
{
    // Arrange
    (void)command(BOLUS);
    mDevice.onPhoneDisconnected(phone());

    // Act
    answerBolus(mBoluses[0], SafetyRejectReason::REQUEST_TOO_OLD);
    (void)command(BOLUS);

    // Assert
    EXPECT_EQ(mBoluses.size(), 2U);
    mDevice.onPhoneDisconnected(phone());
    EXPECT_EQ(sConnRefs, 0);
}

TEST_F(InsulinDeliveryDeviceTest, unsentResponse_Should_NotBlockAStopForever)
{
    // Arrange
    int stops = 0;
    mDispatcher.subscribe<StopTherapy>([&stops](const StopTherapy &) { ++stops; });
    sIndicateError = -ENOMEM;
    EXPECT_EQ(askStatusReader(), 4);
    k_msleep(31000);

    // Act
    sIndicateError = 0;
    const ssize_t result = command({0x5A, 0x0F, 0x33});

    // Assert
    EXPECT_EQ(result, 3);
    EXPECT_EQ(stops, 1);
    mDevice.onPhoneDisconnected(phone());
    EXPECT_EQ(sConnRefs, 0);
}

TEST_F(InsulinDeliveryDeviceTest, unconfirmedResponse_Should_KeepTheControlPoints)
{
    // Arrange
    EXPECT_EQ(askStatusReader(), 4);
    runWork();

    // Act
    k_msleep(31000);

    // Assert: its buffer is still in use
    EXPECT_EQ(command(CANCEL_TBR), BT_GATT_ERR(BT_ATT_ERR_PROCEDURE_IN_PROGRESS));
    confirmAll();
    EXPECT_EQ(sConnRefs, 0);
}

TEST_F(InsulinDeliveryDeviceTest, basalProfile_Should_ReportAnError_When_PartOfItIsLost)
{
    // Arrange: 4 blocks need two notifications
    PumpTherapySnapshot pump{};
    BasalProfile profile{};
    profile.segmentCount = 4U;
    mDevice.onTherapySnapshot(pump);
    runWork();
    confirmAll();
    runWork();
    confirmAll();
    BasalTemplateRead read{};
    ASSERT_TRUE(mDispatcher.subscribe<BasalTemplateRead>([&](const auto &event) { read = event; }));

    for (const size_t successes : {0U, 1U})
    {
        sNotified.clear();
        sNotifySuccesses = static_cast<int>(successes);
        sNotifyError = -EIO;
        read = {};

        // Act
        EXPECT_EQ(command({0xAA, 0x0F, 0x01}), 3);
        runWork();
        ASSERT_EQ(read.templateNumber, 1U);
        mDevice.onBasalTemplateView(BasalTemplateView{read.request, 1U, true, SafetyRejectReason::NONE, 1U, profile});
        runWork();

        // Assert
        EXPECT_EQ(sNotified.size(), successes);
        ASSERT_EQ(sSent.size(), 1U);
        EXPECT_EQ(sSent[0].data, (std::vector<uint8_t>{0x55, 0x0F, 0xAA, 0x0F, 0x72}));
        confirmAll();
    }
    sNotifySuccesses = 0;
}

namespace
{
    const std::vector<uint8_t> REPORT_ALL = {0x33, 0x33, 0x0F};
    const std::vector<uint8_t> ABORT = {0x55, 0x0F};
    const std::vector<uint8_t> STOP = {0x5A, 0x0F, 0x33};
    const std::vector<uint8_t> REPORT_OK = {0x0F, 0x0F, 0x33, 0xF0};
    const std::vector<uint8_t> REPORT_NOT_COMPLETED = {0x0F, 0x0F, 0x33, 0x08};
    const std::vector<uint8_t> ABORT_OK = {0x0F, 0x0F, 0x55, 0xF0};
    const std::vector<uint8_t> STOP_OK = {0x55, 0x0F, 0x5A, 0x0F, 0x0F};
} // namespace

class HistoryTest : public InsulinDeliveryDeviceTest
{
protected:
    void SetUp() override
    {
        InsulinDeliveryDeviceTest::SetUp();
        mDispatcher.subscribe<RequestHistoryPage>([this](const RequestHistoryPage &request) {
            mPageRequests.push_back(request.firstSequence);
            if (mAnswerPages)
            {
                mDevice.onHistoryPage(page(request.firstSequence));
            }
        });
        mDispatcher.subscribe<StopTherapy>([this](const StopTherapy &stop) {
            ++mStops;
            mDevice.onRequestAnswer({stop.request, RequestKind::STOP_THERAPY, true});
        });
    }

    void TearDown() override
    {
        sNotifyError = 0;
        mDevice.onPhoneDisconnected(phone());
        InsulinDeliveryDeviceTest::TearDown();
    }

    /// The pump has 20 entries that are one record each.
    static HistoryPage page(uint32_t first)
    {
        HistoryPage page{first, true};
        for (uint32_t i = first; i < 20U && page.count < page.entries.size(); ++i)
        {
            LedgerLogEntry &entry = page.entries[page.count++];
            entry.sequence = i;
            entry.timestamp = 1798968615;
            entry.type = LedgerEventType::REFERENCE_TIME;
        }
        return page;
    }

    ssize_t access(const std::vector<uint8_t> &data)
    {
        return mDevice.onWriteIddRecordAccessControlPoint(phone(), nullptr, data.data(),
                                                          static_cast<uint16_t>(data.size()), 0U, 0U);
    }

    static std::vector<std::vector<uint8_t>> responses()
    {
        std::vector<std::vector<uint8_t>> all{};
        for (const Sent &sent : sSent)
        {
            if (sent.toOnePhone)
            {
                all.push_back(sent.data);
            }
        }
        return all;
    }

    using Responses = std::vector<std::vector<uint8_t>>;
    std::vector<uint32_t> mPageRequests;
    bool mAnswerPages{true};
    int mStops{0};
};

TEST_F(HistoryTest, export_Should_SendEveryRecordOnceBeforeTheResponse)
{
    // Act
    EXPECT_EQ(access(REPORT_ALL), 3);
    runWork();

    // Assert
    ASSERT_EQ(sNotified.size(), 20U);
    for (size_t i = 0U; i < sNotified.size(); ++i)
    {
        EXPECT_EQ(sNotified[i][2], i);
    }
    EXPECT_EQ(mPageRequests, (std::vector<uint32_t>{0U, 16U, 20U}));
    EXPECT_EQ(responses(), (Responses{REPORT_OK}));
    confirmAll();
    EXPECT_EQ(sConnRefs, 0);
}

TEST_F(HistoryTest, export_Should_GoOnWithoutLosingARecord_When_NoBufferIsFree)
{
    // Arrange
    sNotifyError = -ENOMEM;
    sNotifySuccesses = 6;

    // Act
    (void)access(REPORT_ALL);
    runWork();
    EXPECT_EQ(sNotified.size(), 6U);
    sNotifyError = 0;
    sNotifySuccesses = 0;
    k_msleep(150);

    // Assert
    EXPECT_EQ(sNotified.size(), 20U);
    EXPECT_EQ(responses(), (Responses{REPORT_OK}));
}

TEST_F(HistoryTest, export_Should_NotReportSuccess_When_ARecordIsLost)
{
    for (const int sentBefore : {0, 3, 5}) // 3: the record that should have continued the export
    {
        sSent.clear();
        sNotifyError = -EINVAL;
        sNotifySuccesses = sentBefore;
        (void)access(REPORT_ALL);
        runWork();
        EXPECT_EQ(responses(), (Responses{REPORT_NOT_COMPLETED})) << sentBefore;
        confirmAll();
    }
}

TEST_F(HistoryTest, otherRequests_Should_BeRefused_While_AnExportRuns)
{
    // Arrange
    mAnswerPages = false;
    (void)access(REPORT_ALL);
    runWork();

    // Act + Assert
    EXPECT_EQ(access(REPORT_ALL), BT_GATT_ERR(BT_ATT_ERR_PROCEDURE_IN_PROGRESS));
    EXPECT_EQ(askStatusReader(), BT_GATT_ERR(BT_ATT_ERR_PROCEDURE_IN_PROGRESS));
    EXPECT_EQ(command(CANCEL_TBR), BT_GATT_ERR(BT_ATT_ERR_PROCEDURE_IN_PROGRESS));
    EXPECT_EQ(command(BOLUS), BT_GATT_ERR(BT_ATT_ERR_PROCEDURE_IN_PROGRESS));
    EXPECT_TRUE(mBoluses.empty());
}

TEST_F(HistoryTest, abort_Should_EndTheExport_And_IgnoreItsLatePage)
{
    // Arrange
    mAnswerPages = false;
    (void)access(REPORT_ALL);
    runWork();

    // Act
    EXPECT_EQ(access(ABORT), 2);
    mDevice.onHistoryPage(page(0U));
    runWork();

    // Assert
    EXPECT_TRUE(sNotified.empty());
    EXPECT_EQ(responses(), (Responses{ABORT_OK}));
    confirmAll();
    EXPECT_EQ(sConnRefs, 0);
    EXPECT_EQ(askStatusReader(), 4);
}

TEST_F(HistoryTest, stop_Should_WorkAtOnce_And_EndTheExport)
{
    // Arrange
    mAnswerPages = false;
    (void)access(REPORT_ALL);
    runWork();

    // Act
    EXPECT_EQ(command(STOP), 3);

    // Assert
    EXPECT_EQ(mStops, 1);
    runWork();
    EXPECT_EQ(responses(), (Responses{REPORT_NOT_COMPLETED, STOP_OK}));
    EXPECT_EQ(access(REPORT_ALL), BT_GATT_ERR(BT_ATT_ERR_PROCEDURE_IN_PROGRESS));
    confirmAll();
    EXPECT_EQ(sConnRefs, 0);
    EXPECT_EQ(access(REPORT_ALL), 3);
}

TEST_F(HistoryTest, stop_Should_WorkAtOnce_When_TheExportIsWaitingForItsConfirmation)
{
    // Arrange
    (void)access(REPORT_ALL);
    runWork();
    ASSERT_EQ(responses(), (Responses{REPORT_OK}));

    // Act
    EXPECT_EQ(command(STOP), 3);
    runWork();

    // Assert: the phone confirms the export first, which must not end the stop
    EXPECT_EQ(mStops, 1);
    EXPECT_EQ(responses(), (Responses{REPORT_OK, STOP_OK}));
    std::vector<Sent> stop{sSent.back()};
    sSent.pop_back();
    confirmAll();
    EXPECT_EQ(command(CANCEL_TBR), BT_GATT_ERR(BT_ATT_ERR_PROCEDURE_IN_PROGRESS));
    sSent = stop;
    confirmAll();
    EXPECT_EQ(sConnRefs, 0);
}

TEST_F(HistoryTest, export_Should_BeForgotten_When_ThePhoneLeaves)
{
    // Arrange
    mAnswerPages = false;
    (void)access(REPORT_ALL);
    runWork();

    // Act
    mDevice.onPhoneDisconnected(phone());
    mDevice.onHistoryPage(page(0U));
    runWork();

    // Assert
    EXPECT_TRUE(sNotified.empty());
    EXPECT_TRUE(responses().empty());
    EXPECT_EQ(sConnRefs, 0);
}

TEST_F(HistoryTest, badRequests_Should_BeRefusedAtOnce)
{
    EXPECT_EQ(access({0x33}), BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN));
    sSubscribed = false;
    EXPECT_EQ(access(REPORT_ALL), BT_GATT_ERR(BT_ATT_ERR_CCC_IMPROPER_CONF));
}

TEST_F(InsulinDeliveryDeviceTest, features_Should_IndicateChangedValueAfterReboot_And_NotRepeatAfterConfirmation)
{
    // Arrange: stored confirmed features from an earlier firmware version differ from current features
    const IdsPacket current = IdsReadModel::features();
    std::array<uint8_t, 8> previous{};
    std::copy_n(current.data.begin(), previous.size(), previous.begin());
    previous[5] ^= 0x08U;
    gSettings.featuresStored = previous;

    // Act: reboot/init and bonded collector reconnects with security established
    mDevice.init(mDispatcher);
    runWork();
    sSent.clear();
    mDevice.onPhoneSecured(phone());
    runWork();

    // Assert: updated IDD Features is indicated once
    ASSERT_EQ(sSent.size(), 1U);
    const std::vector<uint8_t> expected(current.data.begin(), current.data.begin() + current.length);
    EXPECT_EQ(sSent[0].data, expected);

    // Act: collector confirms indication, then reconnects and reboots again
    confirmAll();
    runWork();
    ASSERT_TRUE(gSettings.featuresStored.has_value());
    EXPECT_EQ(std::vector<uint8_t>(gSettings.featuresStored->begin(), gSettings.featuresStored->end()), expected);
    sSent.clear();

    mDevice.onPhoneSecured(phone());
    runWork();
    EXPECT_TRUE(sSent.empty());

    mDevice.init(mDispatcher);
    mDevice.onPhoneSecured(phone());
    runWork();
    EXPECT_TRUE(sSent.empty());
}
