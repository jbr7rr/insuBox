cmake_minimum_required(VERSION 3.20.0)

set(ZEPHYR_EXTRA_MODULES ${CMAKE_CURRENT_SOURCE_DIR}/../../../modules/googletest)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})

project(tst_dfu)

set(SOURCES
    src/main.cpp
    ../../../lib/dfu/DfuService.cpp
    tst_DfuService.cpp
)

target_include_directories(app PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/fakeInclude
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../lib/dfu
)
target_compile_definitions(app PRIVATE CONFIG_BOOTLOADER_MCUBOOT=1)
target_sources(app PRIVATE ${SOURCES})
target_link_libraries(app PUBLIC gtest_main gmock_main)
