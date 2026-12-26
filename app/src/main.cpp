#include <ble/BLEComm.h>
#include <control/ControlService.h>
#ifdef CONFIG_IB_HMI
#include <hmi/HmiService.h>
#endif
#include <pump/PumpService.h>
#ifdef CONFIG_IB_SHELL
#include <shell/ShellService.h>
#endif
#include <utils/Watchdog.h>

namespace
{
    EventDispatcher eventDispatcher;
    ControlService controlService(eventDispatcher);
    PumpService pumpService(eventDispatcher);
#ifdef CONFIG_IB_HMI
    HmiService hmiService(eventDispatcher);
#endif
#ifdef CONFIG_IB_SHELL
    ShellService shellService(eventDispatcher);
#endif
}

int main(void)
{
    (void)Watchdog::init();
    BLEComm::init(&eventDispatcher);
    pumpService.init();
    controlService.init();
#ifdef CONFIG_IB_HMI
    hmiService.init();
#endif
#ifdef CONFIG_IB_SHELL
    shellService.init();
#endif

    return 0;
}
