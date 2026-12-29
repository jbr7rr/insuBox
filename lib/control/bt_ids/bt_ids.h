#ifndef BT_IDS_H
#define BT_IDS_H

#include <control/bt_ids/InsulinDeliveryDevice.h>

#define BT_UUID_IDS_IDD_STATUS_CHANGED_VAL 0x2b20
#define BT_UUID_IDS_IDD_STATUS_VAL 0x2b21
#define BT_UUID_IDS_IDD_ANNUNCIATION_STATUS_VAL 0x2b22
#define BT_UUID_IDS_IDD_FEATURES_VAL 0x2b23
#define BT_UUID_IDS_IDD_STATUS_READER_CONTROL_POINT_VAL 0x2b24
#define BT_UUID_IDS_COMMAND_CONTROL_POINT_VAL 0x2b25
#define BT_UUID_IDS_COMMAND_DATA_VAL 0x2b26
#define BT_UUID_IDS_IDD_RECORD_ACCESS_CONTROL_POINT_VAL 0x2b27
#define BT_UUID_IDS_IDD_HISTORY_DATA_VAL 0x2b28

namespace bt_ids
{
    void init(InsulinDeliveryDevice &insulinDeliveryDevice);
    const bt_gatt_service_static &getService();
} // namespace bt_ids

#endif // BT_IDS_H
