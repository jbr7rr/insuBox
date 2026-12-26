cmake_minimum_required(VERSION 3.20.0)

set(ZEPHYR_EXTRA_MODULES $ENV{ZEPHYR_BASE}/../insuBox/modules/googletest)
set(DTC_OVERLAY_FILE "board.overlay")
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})

project(tst_power)

set(SOURCES
    src/main.cpp
    mocks/MockGpio.cpp
    ../../../lib/power/insubox/InsuBoxPowerDevice.cpp
    tst_PowerService.cpp
)

target_include_directories(app PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/fakeInclude
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../lib/power/insubox
)
target_sources(app PRIVATE ${SOURCES})
target_link_libraries(app PUBLIC gtest_main gmock_main)
