#include <utils/Watchdog.h>

#include <errno.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>

#ifdef CONFIG_HWINFO
#include <zephyr/drivers/hwinfo.h>
#endif

#ifdef CONFIG_WATCHDOG
#include <zephyr/drivers/watchdog.h>
#endif

#define LOG_LEVEL LOG_LEVEL_INF
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_watchdog);

namespace
{
    bool sWatchdogResetDetected = false;

#if defined(CONFIG_WATCHDOG) && DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(watchdog0))
    const struct device *const sWdtDev = DEVICE_DT_GET(DT_ALIAS(watchdog0));
    int sWdtChannelId = -1;
    uint32_t sFeedIntervalMs = Watchdog::DEFAULT_TIMEOUT_MS / 2U;
    bool sWdtActive = false;

    void feedWorkHandler(struct k_work *work);
    K_WORK_DELAYABLE_DEFINE(sFeedWork, feedWorkHandler);

    void feedWorkHandler(struct k_work *work)
    {
        (void)work;
        if (!sWdtActive)
        {
            return;
        }
        const int err = wdt_feed(sWdtDev, sWdtChannelId);
        if (err != 0)
        {
            LOG_ERR("Failed to feed hardware watchdog: %d", err);
        }
        (void)k_work_reschedule(&sFeedWork, K_MSEC(sFeedIntervalMs));
    }
#endif
} // namespace

int Watchdog::init(uint32_t timeoutMs)
{
    if (timeoutMs < 200U)
    {
        LOG_ERR("Invalid watchdog timeout: %u ms", timeoutMs);
        return -EINVAL;
    }

#ifdef CONFIG_HWINFO
    uint32_t resetCause = 0U;
    const int causeErr = hwinfo_get_reset_cause(&resetCause);
    if (causeErr == 0)
    {
        sWatchdogResetDetected = ((resetCause & RESET_WATCHDOG) != 0U);
        if (sWatchdogResetDetected)
        {
            LOG_ERR("MCU recovered from hardware watchdog reset (cause=0x%08x)", resetCause);
        }
        else
        {
            LOG_INF("MCU boot reset cause: 0x%08x", resetCause);
        }
        (void)hwinfo_clear_reset_cause();
    }
    else if (causeErr != -ENOSYS)
    {
        LOG_WRN("Failed to read hardware reset cause: %d", causeErr);
    }
#endif

#if defined(CONFIG_WATCHDOG) && DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(watchdog0))
    if (!device_is_ready(sWdtDev))
    {
        LOG_ERR("Hardware watchdog device is not ready");
        return -ENODEV;
    }

    struct wdt_timeout_cfg wdtCfg = {};
    wdtCfg.window.min = 0U;
    wdtCfg.window.max = timeoutMs;
    wdtCfg.callback = nullptr;
    wdtCfg.flags = WDT_FLAG_RESET_SOC;

    const int channelId = wdt_install_timeout(sWdtDev, &wdtCfg);
    if (channelId < 0)
    {
        LOG_ERR("Failed to install hardware watchdog timeout: %d", channelId);
        return channelId;
    }

    const int setupErr = wdt_setup(sWdtDev, WDT_OPT_PAUSE_HALTED_BY_DBG);
    if (setupErr != 0)
    {
        LOG_ERR("Failed to start hardware watchdog: %d", setupErr);
        return setupErr;
    }

    sWdtChannelId = channelId;
    sFeedIntervalMs = timeoutMs / 2U;
    sWdtActive = true;
    (void)k_work_reschedule(&sFeedWork, K_MSEC(sFeedIntervalMs));
    LOG_INF("Hardware watchdog started (timeout=%u ms, feed=%u ms)", timeoutMs, sFeedIntervalMs);
#else
    LOG_INF("Hardware watchdog not enabled on this target");
#endif

    return 0;
}

bool Watchdog::wasWatchdogReset()
{
    return sWatchdogResetDetected;
}

int Watchdog::feed()
{
#if defined(CONFIG_WATCHDOG) && DT_NODE_HAS_STATUS_OKAY(DT_ALIAS(watchdog0))
    if (!sWdtActive || sWdtChannelId < 0)
    {
        return -ENODEV;
    }
    return wdt_feed(sWdtDev, sWdtChannelId);
#else
    return 0;
#endif
}
