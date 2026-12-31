
add_subdirectory_ifdef(CONFIG_IB_SFLOAT sfloat)

zephyr_library()
zephyr_library_compile_options(-Wall -Werror)
zephyr_library_sources(
    LocalTime.cpp
    TimeZonePlaces.cpp
    Watchdog.cpp
)
zephyr_library_sources_ifdef(CONFIG_ZMS ZmsStorage.cpp)
