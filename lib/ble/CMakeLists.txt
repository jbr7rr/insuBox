
zephyr_library()
zephyr_library_compile_options(-Wall -Werror)
zephyr_library_sources(BLEComm.cpp)
zephyr_library_sources(DeviceIdentity.cpp)
