cmake_minimum_required(VERSION 3.20.0)

set(ZEPHYR_EXTRA_MODULES $ENV{ZEPHYR_BASE}/../insuBox/modules/googletest)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})

project(tst)

set(SOURCES
    src/main.cpp
    ../../../lib/control/ControlService.cpp
    ../../../lib/control/bt_bas/bt_bas.cpp
    ../../../lib/control/bt_cts/CurrentTimeCodec.cpp
    ../../../lib/control/bt_cts/CurrentTimeWriter.cpp
    ../../../lib/control/bt_ids/AnnunciationIds.cpp
    ../../../lib/control/bt_ids/BasalProfileTransfer.cpp
    ../../../lib/control/bt_ids/HistoryExport.cpp
    ../../../lib/control/bt_ids/IdsCommandCodec.cpp
    ../../../lib/control/bt_ids/IdsCommandHandler.cpp
    ../../../lib/control/bt_ids/IdsHistoryCodec.cpp
    ../../../lib/control/bt_ids/IdsReadModel.cpp
    ../../../lib/control/bt_ids/InsulinDeliveryDevice.cpp
    ../../../lib/pump/TimeZoneManager.cpp
    tst_AnnunciationIds.cpp
    tst_ControlService.cpp
    tst_CurrentTimeCodec.cpp
    tst_CurrentTimeWriter.cpp
    tst_HistoryExport.cpp
    tst_IdsCommandHandler.cpp
    tst_IdsReadModel.cpp
    tst_InsulinDeliveryDevice.cpp
)

target_include_directories(app PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../lib/control/bt_bas
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../lib/control/bt_cts
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../lib/control/bt_ids
)
target_sources(app PRIVATE ${SOURCES})
target_link_libraries(app PUBLIC gtest_main gmock_main)
set_source_files_properties(
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../lib/control/bt_bas/bt_bas.cpp
    PROPERTIES COMPILE_DEFINITIONS "CONFIG_BT_SMP=1"
)
