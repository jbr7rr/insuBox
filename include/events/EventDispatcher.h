#ifndef EVENT_DISPATCHER_H
#define EVENT_DISPATCHER_H

#include <cstddef>
#include <functional>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

/**
 * @brief Base type-erased interface for stored event listener callbacks.
 */
class ICallbackHolder
{
public:
    /**
     * @brief Virtual destructor.
     */
    virtual ~ICallbackHolder() = default;
};

/**
 * @brief Typed wrapper storing a listener callback for a specific event struct.
 *
 * @tparam Event Event struct type handled by this callback.
 */
template <typename Event> class CallbackHolder : public ICallbackHolder
{
public:
    using EventCallback = std::function<void(const Event &)>;
    EventCallback callback;

    /**
     * @brief Construct a CallbackHolder taking ownership of @p cb.
     *
     * @param cb Callable invoked when an @p Event is dispatched.
     */
    explicit CallbackHolder(EventCallback cb) : callback(std::move(cb)) {}
};

/**
 * @brief Helper to generate a compile-time unique ID for each event type.
 */
template <typename T> struct EventID
{
    static const std::size_t id;
};

template <typename T> const std::size_t EventID<T>::id = reinterpret_cast<std::size_t>(&EventID<T>::id);

/**
 * @brief Peer-to-peer typed event bus for inter-service coordination.
 *
 * Concurrency & Memory Contract:
 * - All subscribe() calls must occur during system initialization (no dynamic
 *   allocation after init). Callers must check the boolean return value.
 * - dispatch() is synchronous and non-blocking; listeners performing blocking
 *   I/O, UI rendering, or motor actuation must offload work to their own k_work_q.
 */
class EventDispatcher
{
public:
    static constexpr size_t MAX_LISTENERS_PER_EVENT = 8;

    /**
     * @brief Subscribe a listener to a specific event type.
     *
     * @param callback Non-empty callback invoked synchronously when the event is dispatched.
     * @return True if subscribed, false if callback is empty or listener capacity is full.
     */
    template <typename Event> bool subscribe(std::function<void(const Event &)> callback)
    {
        if (!callback)
        {
            return false;
        }

        auto &listeners = mListeners[EventID<Event>::id];
        if (listeners.size() >= MAX_LISTENERS_PER_EVENT)
        {
            return false;
        }

        listeners.push_back(std::make_shared<CallbackHolder<Event>>(std::move(callback)));
        return true;
    }

    /**
     * @brief Dispatch an event synchronously to all registered listeners of its type.
     *
     * @param event The event to be dispatched.
     */
    template <typename Event> void dispatch(const Event &event)
    {
        const auto it = mListeners.find(EventID<Event>::id);
        if (it == mListeners.end())
        {
            return;
        }

        for (const auto &listener : it->second)
        {
            static_cast<CallbackHolder<Event> *>(listener.get())->callback(event);
        }
    }

private:
    std::unordered_map<std::size_t, std::vector<std::shared_ptr<ICallbackHolder>>> mListeners;
};

#endif // EVENT_DISPATCHER_H
