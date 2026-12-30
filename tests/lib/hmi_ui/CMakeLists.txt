cmake_minimum_required(VERSION 3.20.0)

set(ZEPHYR_EXTRA_MODULES $ENV{ZEPHYR_BASE}/../insuBox/modules/googletest)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})

project(tst_hmi_ui)

set(SOURCES
    src/main.cpp
    ../../../lib/hmi/insubox/assets/ib_font_montserrat_32_digits.c
    ../../../lib/hmi/insubox/ui/MainScreen.cpp
    ../../../lib/hmi/insubox/ui/BolusScreen.cpp
    ../../../lib/hmi/insubox/ui/HoldConfirmScreen.cpp
    ../../../lib/hmi/insubox/ui/AlarmOverlay.cpp
    ../../../lib/hmi/insubox/ui/KeylockOverlay.cpp
    ../../../lib/hmi/insubox/ui/TbrScreen.cpp
    ../../../lib/hmi/insubox/ui/BasalEditorScreen.cpp
    ../../../lib/hmi/insubox/ui/PairPhoneScreen.cpp
    ../../../lib/hmi/insubox/ui/SafetyLimitsScreen.cpp
    ../../../lib/hmi/insubox/ui/StatusScreen.cpp
    ../../../lib/hmi/insubox/ui/SettingsScreen.cpp
    ../../../lib/hmi/insubox/ui/SettingsWidgets.cpp
    ../../../lib/hmi/insubox/ui/TimeScreen.cpp
    ../../../lib/pump/TimeZoneManager.cpp
    tst_MainScreenVfb.cpp
    tst_SafetyUxVfb.cpp
    tst_TherapyUxVfb.cpp
    tst_SettingsLimitsUxVfb.cpp
    tst_PairingText.cpp
    tst_PairPhoneVfb.cpp
    tst_TimeScreenVfb.cpp
    tst_Keylock.cpp
)

target_include_directories(app PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../lib/hmi/insubox/ui
)
target_sources(app PRIVATE ${SOURCES})
target_link_libraries(app PUBLIC gtest_main gmock_main)
