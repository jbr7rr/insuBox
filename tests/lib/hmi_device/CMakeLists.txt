cmake_minimum_required(VERSION 3.20.0)

set(ZEPHYR_EXTRA_MODULES $ENV{ZEPHYR_BASE}/../insuBox/modules/googletest)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})

project(tst_hmi_device)

set(LIB_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../../../lib)
file(GLOB UI_SOURCES ${LIB_DIR}/hmi/insubox/ui/*.cpp)

target_sources(app PRIVATE
    src/main.cpp
    tst_InsuBoxHmiDevice.cpp
    ${LIB_DIR}/hmi/insubox/InsuBoxHmiDevice.cpp
    ${LIB_DIR}/hmi/insubox/assets/logo_flat_displ.c
    ${UI_SOURCES}
    ${LIB_DIR}/pump/LocalTime.cpp
    ${LIB_DIR}/pump/TimeZoneManager.cpp
    ${LIB_DIR}/pump/TimeZonePlaces.cpp
)
# The device itself, without the Bluetooth stack that CONFIG_IB_HMI_INSUBOX depends on
target_compile_definitions(app PRIVATE
    CONFIG_IB_HMI_INSUBOX=1
    CONFIG_IB_HMI_DISPLAY_TIMEOUT_SEC=600
    CONFIG_IB_HMI_STACK_SIZE=8192
    CONFIG_IB_BT_MAX_CLIENT_CONNECTIONS=1
    CONFIG_BT_MAX_CONN=3
)
target_include_directories(app PRIVATE ${LIB_DIR}/hmi/insubox/ui)
target_link_libraries(app PUBLIC gtest_main gmock_main)
