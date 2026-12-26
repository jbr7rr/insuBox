#ifndef UTILS_MUTEX_H
#define UTILS_MUTEX_H

#include <zephyr/kernel.h>

namespace utils
{

    /**
     * @brief C++ mutex wrapper around Zephyr `k_mutex`.
     */
    class mutex
    {
    public:
        /**
         * @brief Construct and initialize the underlying Zephyr `k_mutex`.
         */
        mutex()
        {
            (void)k_mutex_init(&m_mutex);
        }

        /**
         * @brief Destroy the mutex.
         */
        ~mutex() = default;

        /**
         * @brief Lock the mutex, blocking indefinitely until available.
         */
        void lock()
        {
            (void)k_mutex_lock(&m_mutex, K_FOREVER);
        }

        /**
         * @brief Unlock the mutex.
         */
        void unlock()
        {
            (void)k_mutex_unlock(&m_mutex);
        }

        /**
         * @brief Attempt to lock the mutex without blocking.
         *
         * @return True if the mutex was acquired, false otherwise.
         */
        bool try_lock()
        {
            return k_mutex_lock(&m_mutex, K_NO_WAIT) == 0;
        }

        mutex(const mutex &) = delete;
        mutex &operator=(const mutex &) = delete;
        mutex(mutex &&) = delete;
        mutex &operator=(mutex &&) = delete;

    private:
        struct k_mutex m_mutex{};
    };

    /**
     * @brief RAII scoped lock guard for a mutex.
     *
     * @tparam Mutex Mutex type supporting `lock()` and `unlock()`.
     */
    template <typename Mutex> class lock_guard
    {
    public:
        /**
         * @brief Acquire the mutex on construction.
         *
         * @param m Reference to the mutex to lock for the lifetime of this guard.
         */
        explicit lock_guard(Mutex &m) : m_mutex(m)
        {
            m_mutex.lock();
        }

        /**
         * @brief Release the mutex on destruction.
         */
        ~lock_guard()
        {
            m_mutex.unlock();
        }

        lock_guard(const lock_guard &) = delete;
        lock_guard &operator=(const lock_guard &) = delete;
        lock_guard(lock_guard &&) = delete;
        lock_guard &operator=(lock_guard &&) = delete;

    private:
        Mutex &m_mutex;
    };

} // namespace utils

#endif // UTILS_MUTEX_H
