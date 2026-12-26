#ifndef MUTEX_GUARD_H
#define MUTEX_GUARD_H

#include <zephyr/kernel.h>

/**
 * @brief RAII scoped lock guard for a Zephyr `k_mutex`.
 *
 * Acquires the referenced mutex on construction and releases it on destruction,
 * preventing forgotten unlocks on early returns. Non-copyable and non-movable.
 */
class MutexGuard
{
public:
    /**
     * @brief Construct the guard and lock the given mutex indefinitely.
     *
     * @param mutex Reference to an initialized Zephyr `k_mutex` to lock.
     */
    explicit MutexGuard(struct k_mutex &mutex) : mMutex(mutex)
    {
        (void)k_mutex_lock(&mMutex, K_FOREVER);
    }

    /**
     * @brief Destroy the guard and unlock the held mutex.
     */
    ~MutexGuard()
    {
        (void)k_mutex_unlock(&mMutex);
    }

    MutexGuard(const MutexGuard &) = delete;
    MutexGuard &operator=(const MutexGuard &) = delete;
    MutexGuard(MutexGuard &&) = delete;
    MutexGuard &operator=(MutexGuard &&) = delete;

private:
    struct k_mutex &mMutex;
};

#endif // MUTEX_GUARD_H
