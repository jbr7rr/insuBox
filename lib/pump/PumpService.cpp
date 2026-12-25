#include <pump/PumpService.h>
#include <pump/VirtualPumpDevice.h>
#include <pump/insubox/InsuBoxDevice.h>

#define LOG_LEVEL LOG_LEVEL_DBG
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ib_pump_service);

PumpService::PumpService(EventDispatcher &dispatcher) : PumpService(dispatcher, getPumpDevice(*this)) {}

PumpService::PumpService(EventDispatcher &dispatcher, IPumpDevice &pumpDevice)
    : mDispatcher(dispatcher), mPumpDevice(pumpDevice)
{
    LOG_DBG("PumpService constructor");

    const bool subBolus = mDispatcher.subscribe<BolusRequest>([this](const BolusRequest &request) {
        LOG_DBG("Bolus request received: %f", static_cast<double>(request.amount));
        mPumpDevice.onBolusRequest(request.amount, request.timestamp);
    });

    const bool subStop = mDispatcher.subscribe<StopBolus>([this](const StopBolus &stop) {
        (void)stop;
        LOG_DBG("Stop bolus request received");
        mPumpDevice.onStopBolusRequest();
    });

    const bool subRetract = mDispatcher.subscribe<RetractRequest>([this](const RetractRequest &retract) {
        (void)retract;
        LOG_DBG("Retract request received");
        mPumpDevice.onRetractRequest();
    });

    const bool subPrime = mDispatcher.subscribe<PrimeRequest>([this](const PrimeRequest &prime) {
        (void)prime;
        LOG_DBG("Prime request received");
        mPumpDevice.onPrimeRequest();
    });

    if (!subBolus || !subStop || !subRetract || !subPrime)
    {
        LOG_ERR("PumpService failed to subscribe to all pump events (bolus=%d stop=%d retract=%d prime=%d)", subBolus,
                subStop, subRetract, subPrime);
    }
}

PumpService::~PumpService() {}

void PumpService::init()
{
    LOG_DBG("Initializing PumpService");
    mPumpDevice.init();
}

void PumpService::pumpStatusUpdate(const PumpStatus &status)
{
    mDispatcher.dispatch<PumpStatus>(status);
}

void PumpService::bolusProgressUpdate(const BolusProgressUpdate &update)
{
    LOG_DBG("Bolus progress update: requested %.2f, delivered %.2f, timestamp %lld",
            static_cast<double>(update.requestedAmount), static_cast<double>(update.deliveredAmount),
            update.deliveredTimestamp);
    mDispatcher.dispatch<BolusProgressUpdate>(update);
}

IPumpDevice &PumpService::getPumpDevice(IPumpDeviceCallback &pumpDeviceCallback)
{
#ifdef CONFIG_IB_PUMP_INSUBOX
    static InsuBoxDevice pumpDevice(pumpDeviceCallback);
#elif defined(CONFIG_IB_PUMP_VIRTUAL)
    static VirtualPumpDevice pumpDevice(pumpDeviceCallback);
#else
#error "No pump device selected, error in config"
#endif
    return pumpDevice;
}
