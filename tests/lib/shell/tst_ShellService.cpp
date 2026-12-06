#include <gtest/gtest.h>
#include <shell/ShellService.h>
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
    int count = 0;
    float receivedAmount = 0.0f;
    mEventDispatcher.subscribe<BolusRequest>([&](const BolusRequest &request) {
        count++;
        receivedAmount = request.amount;
    });

    const int ret = shell_execute_cmd(mShell, "ib bolus 2.5");

    EXPECT_EQ(ret, 0);
    EXPECT_EQ(count, 1);
    EXPECT_FLOAT_EQ(receivedAmount, 2.5f);
}

TEST_F(ShellServiceTest, bolusCommand_Should_RejectInvalidAmounts)
{
    int count = 0;
    mEventDispatcher.subscribe<BolusRequest>([&](const BolusRequest &) { count++; });

    EXPECT_EQ(shell_execute_cmd(mShell, "ib bolus abc"), -EINVAL);
    EXPECT_EQ(shell_execute_cmd(mShell, "ib bolus -1.0"), -EINVAL);
    EXPECT_EQ(shell_execute_cmd(mShell, "ib bolus 0"), -EINVAL);
    EXPECT_EQ(shell_execute_cmd(mShell, "ib bolus 1.5x"), -EINVAL);
    EXPECT_EQ(count, 0);
}

TEST_F(ShellServiceTest, stopCommand_Should_DispatchStopBolus)
{
    int count = 0;
    mEventDispatcher.subscribe<StopBolus>([&](const StopBolus &) { count++; });

    EXPECT_EQ(shell_execute_cmd(mShell, "ib stop"), 0);
    EXPECT_EQ(count, 1);
}

TEST_F(ShellServiceTest, retractCommand_Should_DispatchRetractRequest)
{
    int count = 0;
    mEventDispatcher.subscribe<RetractRequest>([&](const RetractRequest &) { count++; });

    EXPECT_EQ(shell_execute_cmd(mShell, "ib retract"), 0);
    EXPECT_EQ(count, 1);
}

TEST_F(ShellServiceTest, primeCommand_Should_DispatchPrimeRequest)
{
    int count = 0;
    mEventDispatcher.subscribe<PrimeRequest>([&](const PrimeRequest &) { count++; });

    EXPECT_EQ(shell_execute_cmd(mShell, "ib prime"), 0);
    EXPECT_EQ(count, 1);
}

TEST_F(ShellServiceTest, btAccept_Should_ReturnError_When_NoPendingRequest)
{
    int count = 0;
    mEventDispatcher.subscribe<BtPassKeyConfirmResponse>([&](const BtPassKeyConfirmResponse &) { count++; });

    EXPECT_EQ(shell_execute_cmd(mShell, "ib bt accept"), -ENOENT);
    EXPECT_EQ(shell_execute_cmd(mShell, "ib bt reject"), -ENOENT);
    EXPECT_EQ(count, 0);
}

TEST_F(ShellServiceTest, btAccept_Should_DispatchConfirmResponse_When_RequestPending)
{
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

    EXPECT_EQ(shell_execute_cmd(mShell, "ib bt accept"), 0);
    EXPECT_EQ(count, 1);
    EXPECT_EQ(receivedConn, fakeConn);
    EXPECT_TRUE(receivedAccept);

    // Pending request must be cleared after response
    EXPECT_EQ(shell_execute_cmd(mShell, "ib bt accept"), -ENOENT);
}

TEST_F(ShellServiceTest, btReject_Should_DispatchRejectResponse_When_RequestPending)
{
    struct bt_conn *fakeConn = reinterpret_cast<struct bt_conn *>(0x5678);
    int count = 0;
    bool receivedAccept = true;
    mEventDispatcher.subscribe<BtPassKeyConfirmResponse>([&](const BtPassKeyConfirmResponse &resp) {
        count++;
        receivedAccept = resp.accept;
    });

    mEventDispatcher.dispatch<BtPassKeyConfirmRequest>({fakeConn, 111222});

    EXPECT_EQ(shell_execute_cmd(mShell, "ib bt reject"), 0);
    EXPECT_EQ(count, 1);
    EXPECT_FALSE(receivedAccept);
}

TEST_F(ShellServiceTest, btDisconnect_Should_ClearPendingPairingRequest)
{
    struct bt_conn *fakeConn = reinterpret_cast<struct bt_conn *>(0x9abc);
    mEventDispatcher.dispatch<BtPassKeyConfirmRequest>({fakeConn, 333444});
    mEventDispatcher.dispatch<BtBluetoothStateChanged>({fakeConn, BtState::BT_STATE_DISCONNECTED});

    EXPECT_EQ(shell_execute_cmd(mShell, "ib bt accept"), -ENOENT);
}

TEST_F(ShellServiceTest, statusCommand_Should_PrintObservedEvents)
{
    mEventDispatcher.dispatch<BolusProgressUpdate>({3.0f, 100, 1.5f, 105, false});
    mEventDispatcher.dispatch<BtBluetoothStateChanged>({nullptr, BtState::BT_STATE_CONNECTED});
    shell_backend_dummy_clear_output(mShell);

    EXPECT_EQ(shell_execute_cmd(mShell, "ib status"), 0);

    size_t outputLen = 0;
    const char *output = shell_backend_dummy_get_output(mShell, &outputLen);
    ASSERT_GT(outputLen, 0U);
    EXPECT_NE(std::strstr(output, "1.50 / 3.00"), nullptr) << "Actual output:\n" << output;
    EXPECT_NE(std::strstr(output, "BT state: connected"), nullptr) << "Actual output:\n" << output;
}

TEST_F(ShellServiceTest, dispatch_Should_ListAvailableEvents_When_NoEventGiven)
{
    shell_backend_dummy_clear_output(mShell);

    EXPECT_EQ(shell_execute_cmd(mShell, "ib dispatch"), 0);

    size_t outputLen = 0;
    const char *output = shell_backend_dummy_get_output(mShell, &outputLen);
    ASSERT_GT(outputLen, 0U);
    EXPECT_NE(std::strstr(output, "BolusRequest"), nullptr);
    EXPECT_NE(std::strstr(output, "PumpStatus"), nullptr);
    EXPECT_NE(std::strstr(output, "StopBolus"), nullptr);
}

TEST_F(ShellServiceTest, dispatch_Should_DispatchEmptyEvents)
{
    int stopCount = 0;
    int retractCount = 0;
    int primeCount = 0;
    mEventDispatcher.subscribe<StopBolus>([&](const StopBolus &) { stopCount++; });
    mEventDispatcher.subscribe<RetractRequest>([&](const RetractRequest &) { retractCount++; });
    mEventDispatcher.subscribe<PrimeRequest>([&](const PrimeRequest &) { primeCount++; });

    EXPECT_EQ(shell_execute_cmd(mShell, "ib dispatch StopBolus"), 0);
    EXPECT_EQ(shell_execute_cmd(mShell, "ib dispatch RetractRequest"), 0);
    EXPECT_EQ(shell_execute_cmd(mShell, "ib dispatch PrimeRequest"), 0);

    EXPECT_EQ(stopCount, 1);
    EXPECT_EQ(retractCount, 1);
    EXPECT_EQ(primeCount, 1);
}

TEST_F(ShellServiceTest, dispatch_Should_DispatchBolusRequestWithFields)
{
    int count = 0;
    BolusRequest received{};
    mEventDispatcher.subscribe<BolusRequest>([&](const BolusRequest &req) {
        count++;
        received = req;
    });

    EXPECT_EQ(shell_execute_cmd(mShell, "ib dispatch BolusRequest 3.25 1700000000"), 0);

    EXPECT_EQ(count, 1);
    EXPECT_FLOAT_EQ(received.amount, 3.25f);
    EXPECT_EQ(received.timestamp, static_cast<time_t>(1700000000));
}

TEST_F(ShellServiceTest, dispatch_Should_DispatchPumpStatusWithHexEnumsSFloatAndOptionals)
{
    int count = 0;
    PumpStatus received{};
    mEventDispatcher.subscribe<PumpStatus>([&](const PumpStatus &status) {
        count++;
        received = status;
    });

    EXPECT_EQ(shell_execute_cmd(mShell, "ib dispatch PumpStatus 0x55 0x96 125.5 1"), 0);
    ASSERT_EQ(count, 1);
    ASSERT_TRUE(received.therapyControlState.has_value());
    EXPECT_EQ(received.therapyControlState.value(), TherapyControlState::RUN);
    ASSERT_TRUE(received.operationalState.has_value());
    EXPECT_EQ(received.operationalState.value(), OperationalState::READY);
    ASSERT_TRUE(received.reservoirLevel.has_value());
    EXPECT_EQ(received.reservoirLevel.value().value(), SFloat(125.5f).value());
    EXPECT_FLOAT_EQ(received.reservoirLevel.value().toFloat(), 125.5f);
    ASSERT_TRUE(received.reservoirAttached.has_value());
    EXPECT_TRUE(received.reservoirAttached.value());

    EXPECT_EQ(shell_execute_cmd(mShell, "ib dispatch PumpStatus - 0x3C none false"), 0);
    ASSERT_EQ(count, 2);
    EXPECT_FALSE(received.therapyControlState.has_value());
    ASSERT_TRUE(received.operationalState.has_value());
    EXPECT_EQ(received.operationalState.value(), OperationalState::STANDBY);
    EXPECT_FALSE(received.reservoirLevel.has_value());
    ASSERT_TRUE(received.reservoirAttached.has_value());
    EXPECT_FALSE(received.reservoirAttached.value());
}

TEST_F(ShellServiceTest, dispatch_Should_DispatchPumpAnnunciationStatus)
{
    int count = 0;
    PumpAnnunciationStatus received{};
    mEventDispatcher.subscribe<PumpAnnunciationStatus>([&](const PumpAnnunciationStatus &status) {
        count++;
        received = status;
    });

    EXPECT_EQ(shell_execute_cmd(mShell, "ib dispatch PumpAnnunciationStatus 0x003C 1"), 0);
    EXPECT_EQ(count, 1);
    EXPECT_EQ(received.annunciation, AnnunciationType::OCCLUSION_DETECTED);
    EXPECT_TRUE(received.cancel);
}

TEST_F(ShellServiceTest, dispatch_Should_DispatchBtPassKeyConfirmResponse)
{
    struct bt_conn *fakeConn = reinterpret_cast<struct bt_conn *>(0x2468);
    int count = 0;
    bool accepted = false;
    mEventDispatcher.subscribe<BtPassKeyConfirmResponse>([&](const BtPassKeyConfirmResponse &resp) {
        count++;
        accepted = resp.accept;
    });

    mEventDispatcher.dispatch<BtPassKeyConfirmRequest>({fakeConn, 999888});

    EXPECT_EQ(shell_execute_cmd(mShell, "ib dispatch BtPassKeyConfirmResponse 1"), 0);
    EXPECT_EQ(count, 1);
    EXPECT_TRUE(accepted);
}

TEST_F(ShellServiceTest, dispatch_Should_RejectUnknownEventsAndBadArgs)
{
    int count = 0;
    mEventDispatcher.subscribe<BolusRequest>([&](const BolusRequest &) { count++; });

    EXPECT_EQ(shell_execute_cmd(mShell, "ib dispatch NoSuchEvent"), -ENOENT);
    EXPECT_EQ(shell_execute_cmd(mShell, "ib dispatch BolusRequest 1.5"), -EINVAL);
    EXPECT_EQ(shell_execute_cmd(mShell, "ib dispatch BolusRequest notanumber 10"), -EINVAL);
    EXPECT_EQ(shell_execute_cmd(mShell, "ib dispatch StopBolus extra"), -EINVAL);
    EXPECT_EQ(count, 0);
}
