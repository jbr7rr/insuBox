#include "bt_bas.h"
#include "bt_cts.h"
#include "fakes.h"
#include <ble/BleServiceMessages.h>
#include <cerrno>
#include <control/ControlService.h>
#include <control/CtsEnums.h>
#include <events/EventDispatcher.h>
#include <gtest/gtest.h>
#include <power/PowerServiceMessages.h>
#include <pump/PumpServiceMessages.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/kernel.h>

extern "C" {
ssize_t bt_gatt_attr_read_service(struct bt_conn *, const struct bt_gatt_attr *, void *, uint16_t, uint16_t)
{
    return 0;
}

ssize_t bt_gatt_attr_read_chrc(struct bt_conn *, const struct bt_gatt_attr *, void *, uint16_t, uint16_t)
{
    return 0;
}

ssize_t bt_gatt_attr_read_ccc(struct bt_conn *, const struct bt_gatt_attr *, void *, uint16_t, uint16_t)
{
    return 0;
}

ssize_t bt_gatt_attr_write_ccc(struct bt_conn *, const struct bt_gatt_attr *, const void *, uint16_t, uint16_t, uint8_t)
{
    return 0;
}
}

namespace
{
    int sCtsInitCalls = 0;
    int sCtsUpdateCalls = 0;
    int sCtsNotifyCalls = 0;
    uint8_t sLastAdjustReason = 0U;
    TimeZoneSetting sLastTimeZone{};

    void runWork()
    {
        k_msleep(20);
    }
} // namespace

namespace bt_cts
{
    void init(EventDispatcher &)
    {
        ++sCtsInitCalls;
    }

    void update(const TimeZoneSetting &timeZone)
    {
        ++sCtsUpdateCalls;
        sLastTimeZone = timeZone;
    }

    void notifyCurrentTime(uint8_t adjustReason)
    {
        ++sCtsNotifyCalls;
        sLastAdjustReason = adjustReason;
    }
} // namespace bt_cts

class ControlServiceTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        sCtsInitCalls = 0;
        sCtsUpdateCalls = 0;
        sCtsNotifyCalls = 0;
        sLastAdjustReason = 0U;
        sLastTimeZone = {};
        resetFakeGattNotify();
    }

    EventDispatcher mDispatcher;
};

TEST_F(ControlServiceTest, init_Should_InitializeCtsService)
{
    // Arrange
    ControlService service(mDispatcher);

    // Act
    service.init();

    // Assert
    EXPECT_EQ(sCtsInitCalls, 1);
}

TEST_F(ControlServiceTest, therapySnapshot_Should_ForwardTimeZoneToCts)
{
    // Arrange
    ControlService service(mDispatcher);
    service.init();
    PumpTherapySnapshot snapshot{};
    snapshot.timeZone.source = TimeZoneSource::OTHER;
    snapshot.timeZone.offsets.standardOffsetMinutes = 120;

    // Act
    mDispatcher.dispatch(snapshot);

    // Assert
    EXPECT_EQ(sCtsUpdateCalls, 1);
    EXPECT_EQ(sLastTimeZone.source, TimeZoneSource::OTHER);
    EXPECT_EQ(sLastTimeZone.offsets.standardOffsetMinutes, 120);
}

TEST_F(ControlServiceTest, currentTimeChanged_Should_ForwardAdjustReasonToCts)
{
    // Arrange
    ControlService service(mDispatcher);
    service.init();
    constexpr uint8_t REASON = static_cast<uint8_t>(CtsAdjustReason::CHANGE_OF_TIME_ZONE) |
                               static_cast<uint8_t>(CtsAdjustReason::MANUAL_TIME_UPDATE);

    // Act
    mDispatcher.dispatch(CurrentTimeChanged{REASON});

    // Assert
    EXPECT_EQ(sCtsNotifyCalls, 1);
    EXPECT_EQ(sLastAdjustReason, REASON);
}

TEST_F(ControlServiceTest, batteryStatus_Should_ForwardToBas)
{
    // Arrange
    ControlService service(mDispatcher);
    service.init();
    BatteryStatus status{};
    status.batteryValid = true;
    status.socPercent = 73U;

    // Act
    mDispatcher.dispatch(status);
    runWork();

    // Assert
    ASSERT_EQ(fakeGattNotifications().size(), 1U);
    EXPECT_EQ(fakeGattNotifications()[0], (std::vector<uint8_t>{73U}));
}

TEST_F(ControlServiceTest, batteryStatus_Should_RetryAfterFailedNotify_When_SamePercentArrives)
{
    // Arrange
    ControlService service(mDispatcher);
    service.init();
    BatteryStatus tenPercent{};
    tenPercent.batteryValid = true;
    tenPercent.socPercent = 10U;
    BatteryStatus ninePercent{};
    ninePercent.batteryValid = true;
    ninePercent.socPercent = 9U;

    // Act
    mDispatcher.dispatch(tenPercent);
    runWork();
    resetFakeGattNotify(-ENOMEM, 0);
    mDispatcher.dispatch(ninePercent);
    runWork();
    resetFakeGattNotify(0, 0);
    mDispatcher.dispatch(ninePercent);
    runWork();
    mDispatcher.dispatch(ninePercent);
    runWork();

    // Assert
    ASSERT_EQ(fakeGattNotifications().size(), 1U);
    EXPECT_EQ(fakeGattNotifications()[0], (std::vector<uint8_t>{9U}));
}
