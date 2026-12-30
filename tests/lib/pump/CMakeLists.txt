cmake_minimum_required(VERSION 3.20.0)

set(ZEPHYR_EXTRA_MODULES $ENV{ZEPHYR_BASE}/../insuBox/modules/googletest)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})

project(tst)

set(SOURCES
    src/main.cpp
    mocks/MockGpio.cpp
    ../../../lib/pump/insubox/motor/Drv8426eDriver.cpp
    ../../../lib/pump/insubox/buzzer/Buzzer.cpp
    tst_PosSensorMath.cpp
    tst_Motor.cpp
    tst_Drv8426eDriver.cpp
    tst_Buzzer.cpp
    tst_InsuBoxDevice.cpp
    tst_DeliveryLedger.cpp
    tst_NvsReadErrors.cpp
    tst_SafetySupervisor.cpp
    tst_BasalScheduler.cpp
    tst_TimeZoneManager.cpp
    tst_AlarmAudioManager.cpp
    tst_PumpService.cpp
    tst_ActiveAnnunciations.cpp
)

target_include_directories(app PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/fakeInclude
    ${ZEPHYR_BASE}/subsys/settings/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../lib/pump/insubox/motor
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../lib/pump/insubox/buzzer
)
target_sources(app PRIVATE ${SOURCES})
target_link_libraries(app PUBLIC gtest_main gmock_main)

# tst_NvsReadErrors.cpp lets single flash reads fail
zephyr_ld_options(-Wl,--wrap=nvs_read)
