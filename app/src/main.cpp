#include <ble/BLEComm.h>
#include <control/ControlService.h>
#ifdef CONFIG_IB_DFU
#include <dfu/DfuService.h>
#endif
#ifdef CONFIG_IB_HMI
#include <hmi/HmiService.h>
#endif
#ifdef CONFIG_IB_POWER
#include <power/PowerService.h>
#endif
#include <pump/PumpService.h>
#ifdef CONFIG_IB_SHELL
#include <shell/ShellService.h>
#endif
#include <utils/IClock.h>
#include <utils/Watchdog.h>

namespace
{
    EventDispatcher eventDispatcher;
    ControlService controlService(eventDispatcher);
    PumpService pumpService(eventDispatcher);
#ifdef CONFIG_IB_POWER
    PowerService powerService(eventDispatcher);
#endif
#ifdef CONFIG_IB_DFU
    DfuService dfuService(eventDispatcher);
#endif
#ifdef CONFIG_IB_HMI
    HmiService hmiService(eventDispatcher);
#endif
#ifdef CONFIG_IB_SHELL
    ShellService shellService(eventDispatcher);
#endif
}

int main(void)
{
    const int watchdogRc = Watchdog::init();
#ifdef CONFIG_ARCH_POSIX
    // The simulator has no clock of its own: start with the computer's time. It can be changed afterwards.
    struct timespec hostTime = {};
    if (clock_gettime(CLOCK_REALTIME, &hostTime) == 0)
    {
        (void)SystemClock{}.set(hostTime.tv_sec);
    }
#endif
    BLEComm::init(&eventDispatcher);
    pumpService.init();
#ifdef CONFIG_IB_POWER
    const int powerRc = powerService.init();
#else
    const int powerRc = 0;
#endif
    controlService.init();
#ifdef CONFIG_IB_HMI
    hmiService.init();
#endif
#ifdef CONFIG_IB_DFU
    const int dfuRc = dfuService.init();
    const bool systemHealthy = (watchdogRc == 0) && !pumpService.hasInitFailure() && (powerRc == 0) && (dfuRc == 0);
    (void)dfuService.confirmBootImage(systemHealthy);
#else
    (void)watchdogRc;
    (void)powerRc;
#endif
#ifdef CONFIG_IB_SHELL
    shellService.init();
#endif

    return 0;
}
