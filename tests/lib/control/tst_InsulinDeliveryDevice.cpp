#include "AnnunciationIds.h"
#include "bt_ids.h"
#include "fakes.h"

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

    std::array<struct bt_gatt_attr, 4> sAttrs{};
    std::vector<Sent> sSent;
    int sIndicateError = 0;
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
            item.params->_ref = 0U;
            item.params->destroy(item.params);
        }
    }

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
    return true;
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

void bt_ids::init(IInsulinDeliveryDeviceCallback &) {}

const bt_gatt_service_static &bt_ids::getService()
{
    static const bt_gatt_service_static service{sAttrs.data(), sAttrs.size()};
    return service;
}

class TestDevice : public InsulinDeliveryDevice
{
public:
    using InsulinDeliveryDevice::init;
    using InsulinDeliveryDevice::onIddAnnunciationStatusUpdated;
    using InsulinDeliveryDevice::onWriteIddStatusReaderControlPoint;
};

class InsulinDeliveryDeviceTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        gSettings = {};
        sIndicateError = 0;
        mDevice.init();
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
        k_msleep(150);
        confirmAll();
        mDevice.onIddAnnunciationStatusUpdated(AnnunciationType::BATTERY_LOW, true);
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
    mDevice.onIddAnnunciationStatusUpdated(AnnunciationType::BATTERY_LOW, false);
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

    // Act
    for (uint16_t i = 0U; i < AnnunciationIds::BLOCK; ++i)
    {
        mDevice.onIddAnnunciationStatusUpdated(AnnunciationType::BATTERY_LOW, false);
        mDevice.onIddAnnunciationStatusUpdated(AnnunciationType::BATTERY_LOW, true);
    }
    mDevice.onIddAnnunciationStatusUpdated(AnnunciationType::BATTERY_LOW, false);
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
    mDevice.init();
    mDevice.onIddAnnunciationStatusUpdated(AnnunciationType::BATTERY_LOW, false);
    runWork();
    ASSERT_EQ(sSent.size(), 2U);
    EXPECT_EQ(sSent[0].data[0], 0x01);
}
