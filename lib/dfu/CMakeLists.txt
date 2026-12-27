zephyr_library()

zephyr_library_sources_ifndef(CONFIG_TEST
    DfuService.cpp
    UsbDfuTransport.cpp
)
