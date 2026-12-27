
zephyr_library()
zephyr_library_compile_options(-Wall -Werror)
zephyr_library_sources_ifdef(CONFIG_IB_PUMP_INSUBOX_MOTOR_SHELL InsuBoxDeviceShell.cpp)
zephyr_library_sources(posSensor/PosSensor.cpp)
zephyr_library_sources(buzzer/Buzzer.cpp)
