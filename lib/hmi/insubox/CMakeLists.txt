
zephyr_library()
zephyr_library_compile_options(-Wall -Werror)
zephyr_library_sources(InsuBoxHmiDevice.cpp)
zephyr_library_sources(ui/MainScreen.cpp)
zephyr_library_sources(assets/logo_flat_displ.c)
zephyr_library_sources(buzzer/Buzzer.cpp)
