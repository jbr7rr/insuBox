zephyr_library()
zephyr_library_compile_options(-Wall -Werror)
zephyr_library_sources(PowerService.cpp)
zephyr_library_sources_ifdef(CONFIG_IB_POWER_VIRTUAL VirtualPowerDevice.cpp)
zephyr_library_sources_ifdef(CONFIG_IB_POWER_INSUBOX insubox/InsuBoxPowerDevice.cpp)

if(CONFIG_IB_DEBUG_DISABLE_USB_INTERLOCK)
  message(WARNING "CONFIG_IB_DEBUG_DISABLE_USB_INTERLOCK is enabled. This option is for bench testing only and must NEVER be enabled in clinical builds.")
endif()
