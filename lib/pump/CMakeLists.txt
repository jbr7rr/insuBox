add_subdirectory_ifdef(CONFIG_IB_PUMP_INSUBOX insubox)

zephyr_library()
zephyr_library_compile_options(-Wall -Werror)
zephyr_library_sources(
    PumpService.cpp
    NvsStorage.cpp
    DeliveryLedger.cpp
    SafetySupervisor.cpp
    BasalScheduler.cpp
    LocalTime.cpp
    TimeZoneManager.cpp
    TimeZonePlaces.cpp
    AlarmAudioManager.cpp
)
zephyr_library_sources(insubox/posSensor/PosSensorMath.cpp)
zephyr_library_sources_ifdef(CONFIG_IB_PUMP_INSUBOX_DEVICE insubox/InsuBoxDevice.cpp)
zephyr_library_sources_ifdef(CONFIG_IB_PUMP_INSUBOX_MOTOR insubox/motor/Motor.cpp)
zephyr_library_sources_ifdef(CONFIG_IB_PUMP_INSUBOX_MOTOR_DRV8428
    insubox/motor/Drv8428Driver.cpp
    insubox/motor/CounterStepTimer.cpp
)
zephyr_library_sources_ifdef(CONFIG_IB_PUMP_INSUBOX_MOTOR_DRV8426E
    insubox/motor/Drv8426eDriver.cpp
    insubox/motor/CounterStepTimer.cpp
)
zephyr_library_sources_ifdef(CONFIG_IB_PUMP_VIRTUAL VirtualPumpDevice.cpp)
if(CONFIG_IB_PUMP_VIRTUAL_SDL_AUDIO)
    target_sources(native_simulator INTERFACE virtual_buzzer_sdl_bottom.c)
endif()
