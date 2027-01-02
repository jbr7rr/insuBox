#ifndef UTILS_ISTORAGE_H
#define UTILS_ISTORAGE_H

#include <cstddef>
#include <cstdint>

/**
 * @brief Fixed numeric ZMS keys for application safety data.
 *
 * All keys stay below `0x80000000` so they never collide with Zephyr `settings_zms`
 * entries (which always set bit 31).
 */
namespace StorageKey
{
    // DeliveryLedger keys (0x0001..0x00FF)
    constexpr uint32_t LIMITS = 0x0001U; ///< Legacy key (read-only migration to THERAPY_CONFIG).
    constexpr uint32_t BASAL = 0x0002U;  ///< Legacy key (read-only migration to THERAPY_CONFIG).
    constexpr uint32_t PLUNGER = 0x0003U;
    constexpr uint32_t INFLIGHT = 0x0004U;
    constexpr uint32_t HISTORY = 0x0005U;
    constexpr uint32_t HISTORY_SHIFT = 0x0006U;
    constexpr uint32_t FAULTS = 0x0007U;
    constexpr uint32_t TIME_ZONE = 0x0008U;
    constexpr uint32_t THERAPY_STOPPED = 0x0009U;
    constexpr uint32_t LOG_SEQ_FLOOR = 0x000AU;
    constexpr uint32_t THERAPY_CONFIG = 0x000BU; ///< Atomic SafetyLimits + BasalProfileTemplates record.

    // DeliveryLedger event log pages: LOG_PAGE_BASE + pageIdx (0..72 -> 0x0100..0x0148)
    constexpr uint32_t LOG_PAGE_BASE = 0x0100U;

    // Hardware driver safety keys (0x0200..0x02FF)
    constexpr uint32_t POS_SENSOR_LUT = 0x0200U;
    constexpr uint32_t MOTOR_PLUNGER_POS = 0x0201U;
    constexpr uint32_t MOTOR_PHASE = 0x0202U;
    constexpr uint32_t DEVICE_END_PLAY = 0x0203U;

    // Upper bound for application keys (bit 31 is reserved for Zephyr settings_zms).
    constexpr uint32_t MAX_APP_KEY = 0x7FFFFFFFU;
} // namespace StorageKey

/**
 * @brief Key-value non-volatile storage interface with end-to-end data integrity checks.
 */
class IStorage
{
public:
    /**
     * @brief Maximum single payload size in bytes (fits inside one 4096-byte ZMS sector with CRC and ATE overhead).
     */
    static constexpr size_t MAX_BLOB_BYTES = 4000U;

    /**
     * @brief Virtual destructor.
     */
    virtual ~IStorage() = default;

    /**
     * @brief Initialize the underlying storage backend.
     *
     * @return 0 on success, or a negative `errno` on failure.
     */
    virtual int init() = 0;

    /**
     * @brief Persist a binary payload under a fixed numeric key with integrity protection.
     *
     * @param key Numeric storage key (`<= StorageKey::MAX_APP_KEY`).
     * @param data Pointer to binary payload to write.
     * @param len Payload length in bytes (`1..MAX_BLOB_BYTES`).
     * @return 0 on success, or a negative `errno` on failure.
     */
    virtual int write(uint32_t key, const void *data, size_t len) = 0;

    /**
     * @brief Read and verify a previously persisted binary payload.
     *
     * @param key Numeric storage key (`<= StorageKey::MAX_APP_KEY`).
     * @param data Destination buffer.
     * @param maxLen Capacity of destination buffer in bytes.
     * @param actualLen Output parameter receiving payload bytes read on success.
     * @return 0 on success, `-ENOENT` if key does not exist, `-EILSEQ` if stored data is damaged
     *         (checksum mismatch or truncated), `-ENOSPC` if stored payload exceeds @p maxLen,
     *         or another negative `errno` on backend read failure.
     */
    virtual int read(uint32_t key, void *data, size_t maxLen, size_t &actualLen) = 0;

    /**
     * @brief Delete a persisted key.
     *
     * @param key Numeric storage key to remove (`<= StorageKey::MAX_APP_KEY`).
     * @return 0 on success (including if key was absent), or a negative `errno` on failure.
     */
    virtual int remove(uint32_t key) = 0;
};

#endif // UTILS_ISTORAGE_H
