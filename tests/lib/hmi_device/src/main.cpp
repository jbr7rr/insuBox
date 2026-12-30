#include "gtest/gtest.h"

#include <posix_board_if.h>
#include <zephyr/logging/log_ctrl.h>

extern "C" int main(void)
{
    ::testing::InitGoogleTest();
    const int ret = RUN_ALL_TESTS();

    // LVGL and HMI timers stay armed after the tests, so native_sim does not stop by itself: exit like ztest does.
    LOG_PANIC();
    posix_exit(ret);
}
