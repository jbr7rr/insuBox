
zephyr_library()
zephyr_library_compile_options(-Wall -Werror)
zephyr_library_sources_ifdef(CONFIG_IB_PUMP_INSUBOX_MOTOR_SHELL InsuBoxDeviceShell.cpp)
zephyr_library_sources(posSensor/PosSensor.cpp)
zephyr_library_sources(buzzer/Buzzer.cpp)

if(CONFIG_IB_DEBUG_RELAX_CALIBRATION_JITTER)
  message(WARNING "CONFIG_IB_DEBUG_RELAX_CALIBRATION_JITTER is enabled. This option is for bench testing only and must NEVER be enabled in clinical builds.")
endif()
