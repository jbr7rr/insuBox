#include <gtest/gtest.h>
#include <shell/ShellService.h>
#include <utils/TimeZonePlaces.h>
#include <zephyr/shell/shell_dummy.h>

#include <cstring>

class ShellServiceTest : public ::testing::Test
{
protected:
    EventDispatcher mEventDispatcher;
    ShellService mShellService;
    const struct shell *mShell = nullptr;

    ShellServiceTest() : mShellService(mEventDispatcher) {}

    void SetUp() override
    {
        // Allow the dummy shell backend thread to finish initialization.
        k_sleep(K_MSEC(1));
        mShell = shell_backend_dummy_get_ptr();
        ASSERT_NE(mShell, nullptr);
        mShellService.init();
        shell_backend_dummy_clear_output(mShell);
    }
};

TEST_F(ShellServiceTest, bolusCommand_Should_DispatchBolusRequest)
{
    // Arrange
    int count = 0;
    float receivedAmount = 0.0f;
    mEventDispatcher.subscribe<BolusRequest>([&](const BolusRequest &request) {
        count++;
        receivedAmount = request.amount;
    });

    // Act
    const int ret = shell_execute_cmd(mShell, "ib bolus 2.5");

    // Assert
    EXPECT_EQ(ret, 0);
    EXPECT_EQ(count, 1);
    EXPECT_FLOAT_EQ(receivedAmount, 2.5f);
}

TEST_F(ShellServiceTest, bolusCommand_Should_RejectInvalidAmounts)
{
    // Arrange
    int count = 0;
    mEventDispatcher.subscribe<BolusRequest>([&](const BolusRequest &) { count++; });

    // Act
    const int nonNumericRet = shell_execute_cmd(mShell, "ib bolus abc");
    const int negativeRet = shell_execute_cmd(mShell, "ib bolus -1.0");
    const int zeroRet = shell_execute_cmd(mShell, "ib bolus 0");
    const int trailingCharsRet = shell_execute_cmd(mShell, "ib bolus 1.5x");

    // Assert
    EXPECT_EQ(nonNumericRet, -EINVAL);
    EXPECT_EQ(negativeRet, -EINVAL);
    EXPECT_EQ(zeroRet, -EINVAL);
    EXPECT_EQ(trailingCharsRet, -EINVAL);
    EXPECT_EQ(count, 0);
}

TEST_F(ShellServiceTest, stopCommand_Should_DispatchStopBolus)
{
    // Arrange
    int count = 0;
    mEventDispatcher.subscribe<StopBolus>([&](const StopBolus &) { count++; });

    // Act
    const int ret = shell_execute_cmd(mShell, "ib stop");

    // Assert
    EXPECT_EQ(ret, 0);
    EXPECT_EQ(count, 1);
}

TEST_F(ShellServiceTest, retractCommand_Should_DispatchRetractRequest)
{
    // Arrange
    int count = 0;
    mEventDispatcher.subscribe<RetractRequest>([&](const RetractRequest &) { count++; });

    // Act
    const int ret = shell_execute_cmd(mShell, "ib retract");

    // Assert
    EXPECT_EQ(ret, 0);
    EXPECT_EQ(count, 1);
}

TEST_F(ShellServiceTest, primeCommand_Should_DispatchPrimeRequest)
{
    // Arrange
    int count = 0;
    mEventDispatcher.subscribe<PrimeRequest>([&](const PrimeRequest &) { count++; });

    // Act
    const int ret = shell_execute_cmd(mShell, "ib prime");

    // Assert
    EXPECT_EQ(ret, 0);
    EXPECT_EQ(count, 1);
}

TEST_F(ShellServiceTest, btAccept_Should_ReturnError_When_NoPendingRequest)
{
    // Arrange
    int count = 0;
    mEventDispatcher.subscribe<BtPassKeyConfirmResponse>([&](const BtPassKeyConfirmResponse &) { count++; });

    // Act
    const int acceptRet = shell_execute_cmd(mShell, "ib bt accept");
    const int rejectRet = shell_execute_cmd(mShell, "ib bt reject");

    // Assert
    EXPECT_EQ(acceptRet, -ENOENT);
    EXPECT_EQ(rejectRet, -ENOENT);
    EXPECT_EQ(count, 0);
}

TEST_F(ShellServiceTest, btAccept_Should_DispatchConfirmResponse_When_RequestPending)
{
    // Arrange
    struct bt_conn *fakeConn = reinterpret_cast<struct bt_conn *>(0x1234);
    int count = 0;
    struct bt_conn *receivedConn = nullptr;
    bool receivedAccept = false;
    mEventDispatcher.subscribe<BtPassKeyConfirmResponse>([&](const BtPassKeyConfirmResponse &resp) {
        count++;
        receivedConn = resp.conn;
        receivedAccept = resp.accept;
    });
    mEventDispatcher.dispatch<BtPassKeyConfirmRequest>({fakeConn, 654321});

    // Act
    const int firstRet = shell_execute_cmd(mShell, "ib bt accept");
    const int secondRet = shell_execute_cmd(mShell, "ib bt accept");

    // Assert
    EXPECT_EQ(firstRet, 0);
    EXPECT_EQ(count, 1);
    EXPECT_EQ(receivedConn, fakeConn);
    EXPECT_TRUE(receivedAccept);
    // Pending request must be cleared after response
    EXPECT_EQ(secondRet, -ENOENT);
}

TEST_F(ShellServiceTest, btReject_Should_DispatchRejectResponse_When_RequestPending)
{
    // Arrange
    struct bt_conn *fakeConn = reinterpret_cast<struct bt_conn *>(0x5678);
    int count = 0;
    bool receivedAccept = true;
    mEventDispatcher.subscribe<BtPassKeyConfirmResponse>([&](const BtPassKeyConfirmResponse &resp) {
        count++;
        receivedAccept = resp.accept;
    });
    mEventDispatcher.dispatch<BtPassKeyConfirmRequest>({fakeConn, 111222});

    // Act
    const int ret = shell_execute_cmd(mShell, "ib bt reject");

    // Assert
    EXPECT_EQ(ret, 0);
    EXPECT_EQ(count, 1);
    EXPECT_FALSE(receivedAccept);
}

TEST_F(ShellServiceTest, btDisconnect_Should_ClearPendingPairingRequest)
{
    // Arrange
    struct bt_conn *fakeConn = reinterpret_cast<struct bt_conn *>(0x9abc);
    mEventDispatcher.dispatch<BtPassKeyConfirmRequest>({fakeConn, 333444});
    mEventDispatcher.dispatch<BtBluetoothStateChanged>({fakeConn, BtState::BT_STATE_DISCONNECTED});

    // Act
    const int ret = shell_execute_cmd(mShell, "ib bt accept");

    // Assert
    EXPECT_EQ(ret, -ENOENT);
}

TEST_F(ShellServiceTest, statusCommand_Should_PrintObservedEvents)
{
    // Arrange
    mEventDispatcher.dispatch<BolusProgressUpdate>({3.0f, 100, 1.5f, 105, false});
    mEventDispatcher.dispatch<BtBluetoothStateChanged>({nullptr, BtState::BT_STATE_CONNECTED});
    shell_backend_dummy_clear_output(mShell);

    // Act
    const int ret = shell_execute_cmd(mShell, "ib status");

    // Assert
    EXPECT_EQ(ret, 0);
    size_t outputLen = 0;
    const char *output = shell_backend_dummy_get_output(mShell, &outputLen);
    ASSERT_GT(outputLen, 0U);
    EXPECT_NE(std::strstr(output, "1.50 / 3.00"), nullptr) << "Actual output:\n" << output;
    EXPECT_NE(std::strstr(output, "BT state: connected"), nullptr) << "Actual output:\n" << output;
}

TEST_F(ShellServiceTest, dispatch_Should_ListAvailableEvents_When_NoEventGiven)
{
    // Arrange
    shell_backend_dummy_clear_output(mShell);

    // Act
    const int ret = shell_execute_cmd(mShell, "ib dispatch");

    // Assert
    EXPECT_EQ(ret, 0);
    size_t outputLen = 0;
    const char *output = shell_backend_dummy_get_output(mShell, &outputLen);
    ASSERT_GT(outputLen, 0U);
    EXPECT_NE(std::strstr(output, "BolusRequest"), nullptr);
    EXPECT_NE(std::strstr(output, "PumpAnnunciationStatus"), nullptr);
    EXPECT_NE(std::strstr(output, "StopBolus"), nullptr);
}

TEST_F(ShellServiceTest, dispatch_Should_DispatchEmptyEvents)
{
    // Arrange
    int stopCount = 0;
    int retractCount = 0;
    int primeCount = 0;
    mEventDispatcher.subscribe<StopBolus>([&](const StopBolus &) { stopCount++; });
    mEventDispatcher.subscribe<RetractRequest>([&](const RetractRequest &) { retractCount++; });
    mEventDispatcher.subscribe<PrimeRequest>([&](const PrimeRequest &) { primeCount++; });

    // Act
    const int stopRet = shell_execute_cmd(mShell, "ib dispatch StopBolus");
    const int retractRet = shell_execute_cmd(mShell, "ib dispatch RetractRequest");
    const int primeRet = shell_execute_cmd(mShell, "ib dispatch PrimeRequest");

    // Assert
    EXPECT_EQ(stopRet, 0);
    EXPECT_EQ(retractRet, 0);
    EXPECT_EQ(primeRet, 0);
    EXPECT_EQ(stopCount, 1);
    EXPECT_EQ(retractCount, 1);
    EXPECT_EQ(primeCount, 1);
}

TEST_F(ShellServiceTest, dispatch_Should_SetTimeZone_When_PlaceOrOffsetIsKnown)
{
    // Arrange
    int count = 0;
    TimeZoneSetting received{};
    mEventDispatcher.subscribe<SetTimeZone>([&](const SetTimeZone &request) {
        count++;
        received = request.setting;
    });

    // Act + Assert
    EXPECT_EQ(shell_execute_cmd(mShell, "ib dispatch SetTimeZone Europe/Amsterdam"), 0);
    EXPECT_EQ(received.source, TimeZoneSource::PLACE);
    EXPECT_STREQ(TIME_ZONE_PLACES[received.placeIndex].name, "Europe/Amsterdam");

    EXPECT_EQ(shell_execute_cmd(mShell, "ib dispatch SetTimeZone -210"), 0);
    EXPECT_EQ(received.source, TimeZoneSource::OTHER);
    EXPECT_EQ(received.offsets.standardOffsetMinutes, -210);

    EXPECT_NE(shell_execute_cmd(mShell, "ib dispatch SetTimeZone Mars/Base"), 0);
    EXPECT_NE(shell_execute_cmd(mShell, "ib dispatch SetTimeZone 5000"), 0);
    EXPECT_NE(shell_execute_cmd(mShell, "ib dispatch SetTimeZone"), 0);
    EXPECT_EQ(count, 2);
}

TEST_F(ShellServiceTest, dispatch_Should_SetClock)
{
    // Arrange
    int count = 0;
    time_t received = 0;
    mEventDispatcher.subscribe<SetClock>([&](const SetClock &request) {
        count++;
        received = request.time;
    });

    // Act
    const int ret = shell_execute_cmd(mShell, "ib dispatch SetClock 1800000000");

    // Assert
    EXPECT_EQ(ret, 0);
    EXPECT_EQ(count, 1);
    EXPECT_EQ(received, static_cast<time_t>(1800000000));
    EXPECT_EQ(shell_execute_cmd(mShell, "ib dispatch SetClock notanumber"), -EINVAL);
    EXPECT_EQ(shell_execute_cmd(mShell, "ib dispatch SetClock"), -EINVAL);
    EXPECT_EQ(count, 1);
}

TEST_F(ShellServiceTest, timeCommand_Should_PrintWallClock)
{
    // Arrange
    shell_backend_dummy_clear_output(mShell);

    // Act
    const int ret = shell_execute_cmd(mShell, "ib time");

    // Assert
    EXPECT_EQ(ret, 0);
    size_t outputLen = 0;
    const char *output = shell_backend_dummy_get_output(mShell, &outputLen);
    ASSERT_GT(outputLen, 0U);
    EXPECT_NE(std::strstr(output, "Time: "), nullptr) << "Actual output:\n" << output;
}

TEST_F(ShellServiceTest, dispatch_Should_DispatchBolusRequestWithFields)
{
    // Arrange
    int count = 0;
    BolusRequest received{};
    mEventDispatcher.subscribe<BolusRequest>([&](const BolusRequest &req) {
        count++;
        received = req;
    });

    // Act
    const int ret = shell_execute_cmd(mShell, "ib dispatch BolusRequest 3.25 1700000000");

    // Assert
    EXPECT_EQ(ret, 0);
    EXPECT_EQ(count, 1);
    EXPECT_FLOAT_EQ(received.amount, 3.25f);
    EXPECT_EQ(received.timestamp, static_cast<time_t>(1700000000));
}

TEST_F(ShellServiceTest, status_Should_ReflectLatestPumpTherapySnapshot)
{
    // Arrange
    PumpTherapySnapshot snapshot{};
    snapshot.therapyControlState = TherapyControlState::RUN;
    snapshot.operationalState = OperationalState::READY;
    snapshot.reservoirAttached = true;
    mEventDispatcher.dispatch(snapshot);
    shell_backend_dummy_clear_output(mShell);

    // Act
    const int ret = shell_execute_cmd(mShell, "ib status");

    // Assert
    EXPECT_EQ(ret, 0);
    size_t outputLen = 0;
    const char *output = shell_backend_dummy_get_output(mShell, &outputLen);
    ASSERT_GT(outputLen, 0U);
    EXPECT_NE(std::strstr(output, "Pump status: therapy=85, operational=150, reservoirAttached=1"), nullptr);
}

TEST_F(ShellServiceTest, dispatch_Should_DispatchPumpAnnunciationStatus)
{
    // Arrange
    int count = 0;
    PumpAnnunciationStatus received{};
    mEventDispatcher.subscribe<PumpAnnunciationStatus>([&](const PumpAnnunciationStatus &status) {
        count++;
        received = status;
    });

    // Act
    const int ret = shell_execute_cmd(mShell, "ib dispatch PumpAnnunciationStatus 0x003C 1");

    // Assert
    EXPECT_EQ(ret, 0);
    EXPECT_EQ(count, 1);
    EXPECT_EQ(received.annunciation, AnnunciationType::OCCLUSION_DETECTED);
    EXPECT_TRUE(received.cancel);
}

TEST_F(ShellServiceTest, btPairCancelForget_Should_DispatchRequests)
{
    // arrange
    int opened = 0;
    int closed = 0;
    int forgotten = 0;
    mEventDispatcher.subscribe<BtPairingModeRequest>(
        [&](const BtPairingModeRequest &request) { request.enable ? opened++ : closed++; });
    mEventDispatcher.subscribe<BtForgetPhoneRequest>([&](const BtForgetPhoneRequest &) { forgotten++; });

    // act
    EXPECT_EQ(shell_execute_cmd(mShell, "ib bt pair"), 0);
    EXPECT_EQ(shell_execute_cmd(mShell, "ib bt cancel"), 0);
    EXPECT_EQ(shell_execute_cmd(mShell, "ib bt forget"), 0);

    // assert
    EXPECT_EQ(opened, 1);
    EXPECT_EQ(closed, 1);
    EXPECT_EQ(forgotten, 1);
}

TEST_F(ShellServiceTest, btAccept_Should_Fail_When_PairingAlreadyFailed)
{
    // arrange
    struct bt_conn *fakeConn = reinterpret_cast<struct bt_conn *>(0x1357);
    mEventDispatcher.dispatch<BtPassKeyConfirmRequest>({fakeConn, 1234});

    // act
    mEventDispatcher.dispatch<BtPairingStateChanged>({BtPairingState::FAILED, fakeConn, 60U, false});

    // assert
    EXPECT_EQ(shell_execute_cmd(mShell, "ib bt accept"), -ENOENT);
}

TEST_F(ShellServiceTest, dispatch_Should_DispatchBtPassKeyConfirmResponse)
{
    // Arrange
    struct bt_conn *fakeConn = reinterpret_cast<struct bt_conn *>(0x2468);
    int count = 0;
    bool accepted = false;
    mEventDispatcher.subscribe<BtPassKeyConfirmResponse>([&](const BtPassKeyConfirmResponse &resp) {
        count++;
        accepted = resp.accept;
    });
    mEventDispatcher.dispatch<BtPassKeyConfirmRequest>({fakeConn, 999888});

    // Act
    const int ret = shell_execute_cmd(mShell, "ib dispatch BtPassKeyConfirmResponse 1");

    // Assert
    EXPECT_EQ(ret, 0);
    EXPECT_EQ(count, 1);
    EXPECT_TRUE(accepted);
}

TEST_F(ShellServiceTest, dispatch_Should_RejectUnknownEventsAndBadArgs)
{
    // Arrange
    int count = 0;
    mEventDispatcher.subscribe<BolusRequest>([&](const BolusRequest &) { count++; });

    // Act
    const int unknownRet = shell_execute_cmd(mShell, "ib dispatch NoSuchEvent");
    const int missingArgRet = shell_execute_cmd(mShell, "ib dispatch BolusRequest 1.5");
    const int badNumberRet = shell_execute_cmd(mShell, "ib dispatch BolusRequest notanumber 10");
    const int extraArgRet = shell_execute_cmd(mShell, "ib dispatch StopBolus extra");

    // Assert
    EXPECT_EQ(unknownRet, -ENOENT);
    EXPECT_EQ(missingArgRet, -EINVAL);
    EXPECT_EQ(badNumberRet, -EINVAL);
    EXPECT_EQ(extraArgRet, -EINVAL);
    EXPECT_EQ(count, 0);
}

TEST_F(ShellServiceTest, dispatch_Should_SendTherapyRequests)
{
    // Arrange
    int stops = 0;
    int resumes = 0;
    uint16_t canceledId = 0U;
    mEventDispatcher.subscribe<StopTherapy>([&](const StopTherapy &) { ++stops; });
    mEventDispatcher.subscribe<ResumeTherapy>([&](const ResumeTherapy &) { ++resumes; });
    mEventDispatcher.subscribe<CancelBolus>([&](const CancelBolus &request) { canceledId = request.bolusId; });

    // Act and assert
    EXPECT_EQ(shell_execute_cmd(mShell, "ib dispatch StopTherapy"), 0);
    EXPECT_EQ(shell_execute_cmd(mShell, "ib dispatch ResumeTherapy"), 0);
    EXPECT_EQ(shell_execute_cmd(mShell, "ib dispatch CancelBolus 513"), 0);
    EXPECT_EQ(stops, 1);
    EXPECT_EQ(resumes, 1);
    EXPECT_EQ(canceledId, 513U);
}
