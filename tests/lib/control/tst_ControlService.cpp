#include "bt_bas.h"
#include "bt_cts.h"
#include <ble/BleServiceMessages.h>
#include <control/ControlService.h>
#include <events/EventDispatcher.h>
#include <gtest/gtest.h>
#include <power/PowerServiceMessages.h>
#include <pump/PumpServiceMessages.h>

namespace
{
    int sCtsInitCalls = 0;
    int sCtsUpdateCalls = 0;
    TimeZoneSetting sLastTimeZone{};
    int sBasUpdateCalls = 0;
    BatteryStatus sLastBattery{};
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
} // namespace bt_cts

namespace bt_bas
{
    void update(const BatteryStatus &status)
    {
        ++sBasUpdateCalls;
        sLastBattery = status;
    }
} // namespace bt_bas

class ControlServiceTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        sCtsInitCalls = 0;
        sCtsUpdateCalls = 0;
        sLastTimeZone = {};
        sBasUpdateCalls = 0;
        sLastBattery = {};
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

    // Assert
    EXPECT_EQ(sBasUpdateCalls, 1);
    EXPECT_TRUE(sLastBattery.batteryValid);
    EXPECT_EQ(sLastBattery.socPercent, 73U);
}
