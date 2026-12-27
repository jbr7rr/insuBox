#include "DfuTransport.h"

#include <cerrno>
#include <zephyr/logging/log.h>

#if defined(CONFIG_USB_DEVICE_STACK_NEXT) && DT_NODE_EXISTS(DT_NODELABEL(zephyr_udc0))

#include <zephyr/device.h>
#include <zephyr/usb/usbd.h>

LOG_MODULE_REGISTER(ib_usb_dfu_transport, CONFIG_IB_DFU_LOG_LEVEL);

namespace
{
    constexpr uint16_t USB_VID = 0x2FE3U;
    constexpr uint16_t USB_PID = 0x0001U;
    constexpr uint8_t USB_MAX_POWER_2MA = 50U; /* 100 mA */

    USBD_DEVICE_DEFINE(insuboxDfuUsbd, DEVICE_DT_GET(DT_NODELABEL(zephyr_udc0)), USB_VID, USB_PID);
    USBD_DESC_LANG_DEFINE(insuboxDfuLang);
    USBD_DESC_MANUFACTURER_DEFINE(insuboxDfuMfr, "InsuBox");
    USBD_DESC_PRODUCT_DEFINE(insuboxDfuProduct, "InsuBox USB Update");
#ifdef CONFIG_HWINFO
    USBD_DESC_SERIAL_NUMBER_DEFINE(insuboxDfuSn);
#endif
    USBD_DESC_CONFIG_DEFINE(insuboxDfuFsCfgDesc, "FS Configuration");
    USBD_DESC_CONFIG_DEFINE(insuboxDfuHsCfgDesc, "HS Configuration");

    USBD_CONFIGURATION_DEFINE(insuboxDfuFsConfig, USB_SCD_SELF_POWERED, USB_MAX_POWER_2MA, &insuboxDfuFsCfgDesc);
    USBD_CONFIGURATION_DEFINE(insuboxDfuHsConfig, USB_SCD_SELF_POWERED, USB_MAX_POWER_2MA, &insuboxDfuHsCfgDesc);

    bool gTransportInitialized = false;

    int registerCdcAcmConfig(struct usbd_context *ctx, enum usbd_speed speed)
    {
        struct usbd_config_node *cfg = (speed == USBD_SPEED_HS) ? &insuboxDfuHsConfig : &insuboxDfuFsConfig;
        int rc = usbd_add_configuration(ctx, speed, cfg);
        if (rc != 0)
        {
            LOG_ERR("Failed to add USB configuration (%d): %d", static_cast<int>(speed), rc);
            return rc;
        }

        rc = usbd_register_class(ctx, "cdc_acm_0", speed, 1U);
        if (rc != 0)
        {
            LOG_ERR("Failed to register cdc_acm_0 class (%d): %d", static_cast<int>(speed), rc);
            return rc;
        }

        return usbd_device_set_code_triple(ctx, speed, USB_BCC_MISCELLANEOUS, 0x02U, 0x01U);
    }

    int initUsbDevice()
    {
        int rc = usbd_add_descriptor(&insuboxDfuUsbd, &insuboxDfuLang);
        if (rc != 0)
        {
            return rc;
        }

        rc = usbd_add_descriptor(&insuboxDfuUsbd, &insuboxDfuMfr);
        if (rc != 0)
        {
            return rc;
        }

        rc = usbd_add_descriptor(&insuboxDfuUsbd, &insuboxDfuProduct);
        if (rc != 0)
        {
            return rc;
        }

#ifdef CONFIG_HWINFO
        rc = usbd_add_descriptor(&insuboxDfuUsbd, &insuboxDfuSn);
        if (rc != 0)
        {
            return rc;
        }
#endif

        if (USBD_SUPPORTS_HIGH_SPEED && usbd_caps_speed(&insuboxDfuUsbd) == USBD_SPEED_HS)
        {
            rc = registerCdcAcmConfig(&insuboxDfuUsbd, USBD_SPEED_HS);
            if (rc != 0)
            {
                return rc;
            }
        }

        rc = registerCdcAcmConfig(&insuboxDfuUsbd, USBD_SPEED_FS);
        if (rc != 0)
        {
            return rc;
        }

        return usbd_init(&insuboxDfuUsbd);
    }
} // namespace

extern "C" int ib_dfu_transport_enable(void)
{
    if (!gTransportInitialized)
    {
        const int rc = initUsbDevice();
        if (rc != 0)
        {
            LOG_ERR("Failed to initialize USB DFU device: %d", rc);
            return rc;
        }
        gTransportInitialized = true;
    }

    const int rc = usbd_enable(&insuboxDfuUsbd);
    if (rc != 0 && rc != -EALREADY)
    {
        LOG_ERR("Failed to enable USB DFU device: %d", rc);
        return rc;
    }

    return 0;
}

extern "C" int ib_dfu_transport_disable(void)
{
    if (!gTransportInitialized)
    {
        return 0;
    }

    const int rc = usbd_disable(&insuboxDfuUsbd);
    if (rc != 0 && rc != -EALREADY)
    {
        LOG_ERR("Failed to disable USB DFU device: %d", rc);
        return rc;
    }

    return 0;
}

#else

LOG_MODULE_REGISTER(ib_usb_dfu_transport, CONFIG_IB_DFU_LOG_LEVEL);

extern "C" int ib_dfu_transport_enable(void)
{
    LOG_INF("USB DFU transport not present on this target");
    return -ENOTSUP;
}

extern "C" int ib_dfu_transport_disable(void)
{
    return 0;
}

#endif
