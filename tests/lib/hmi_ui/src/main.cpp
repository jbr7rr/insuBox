#include "gtest/gtest.h"

extern "C" int main(void)
{
    ::testing::InitGoogleTest();
    return RUN_ALL_TESTS();
}
