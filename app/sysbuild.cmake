# InsuBox sysbuild customization

# Apply InsuBox v0.3 MCUboot USB-C DFU fragment without overriding MCUboot's default prj.conf
if(BOARD STREQUAL "insubox_v0_3")
    set(mcuboot_EXTRA_CONF_FILE "${CMAKE_CURRENT_LIST_DIR}/sysbuild/mcuboot_insubox_v0_3.conf" CACHE STRING "" FORCE)
endif()

# Warn loudly when building MCUboot with Zephyr's public default development key.
if(SB_CONFIG_BOOTLOADER_MCUBOOT AND NOT SB_CONFIG_BOOT_SIGNATURE_TYPE_NONE)
    if("${SB_CONFIG_BOOT_SIGNATURE_KEY_FILE}" STREQUAL "" OR
       "${SB_CONFIG_BOOT_SIGNATURE_KEY_FILE}" MATCHES "root-(ec-p256|ed25519|rsa-2048)\\.pem$")
        message(WARNING
            "InsuBox: Building with Zephyr's public dev signing key "
            "('${SB_CONFIG_BOOT_SIGNATURE_KEY_FILE}') — DEVKIT/BENCH USE ONLY. "
            "For controlled or personal units, generate a private ECDSA-P256 key and pass "
            "-DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=/path/to/key.pem (see doc/usb_dfu.md)."
        )
    endif()
endif()
