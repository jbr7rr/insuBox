#ifndef FAKE_ZEPHYR_DFU_MCUBOOT_H
#define FAKE_ZEPHYR_DFU_MCUBOOT_H

#include <stdbool.h>
#include <zephyr/fff.h>

#ifdef __cplusplus
extern "C" {
#endif

DECLARE_FAKE_VALUE_FUNC(bool, boot_is_img_confirmed);
DECLARE_FAKE_VALUE_FUNC(int, boot_write_img_confirmed);

#ifdef __cplusplus
}
#endif

#endif // FAKE_ZEPHYR_DFU_MCUBOOT_H
