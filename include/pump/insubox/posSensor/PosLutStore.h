#ifndef POS_LUT_STORE_H
#define POS_LUT_STORE_H

#include <pump/insubox/posSensor/IPosSensor.h>

#include <cstddef>
#include <cstdint>

/**
 * @brief Key-value access used by `PosLutStore`: Zephyr settings on target, a fake in unit tests.
 */
class ILutKeyValueStore
{
public:
    virtual ~ILutKeyValueStore() = default;

    /**
     * @brief Read a stored value.
     *
     * @param key Full settings key.
     * @param buf Destination buffer.
     * @param bufLen Size of @p buf.
     * @return Stored length (more than @p bufLen means truncated), 0 if the key is not stored, negative errno on error.
     */
    virtual int read(const char *key, uint8_t *buf, size_t bufLen) = 0;

    /**
     * @brief Save a value.
     *
     * @return 0 on success, negative errno on error.
     */
    virtual int write(const char *key, const uint8_t *data, size_t len) = 0;

    /**
     * @brief Delete a value. Deleting a key that is not stored is a success.
     *
     * @return 0 on success, negative errno on error.
     */
    virtual int erase(const char *key) = 0;
};

/**
 * @brief Durable rules for the saved Hall position sensor LUT across calibration sweeps and reboots.
 *
 * A sweep marker is saved before a sweep moves the plunger. While it is stored, the saved LUT is not loaded at
 * boot. Only a passing sweep (`commitPassed()`) or a deliberate stop (`restoreAfterStop()`) removes it. A failed
 * sweep (`rejectSaved()`) keeps it. So a failed sweep never leaves a rejected LUT that a reboot or a later stop can
 * load again, even when storage fails while the LUT is deleted. A power loss mid-sweep also leaves the marker: the
 * unit then boots uncalibrated (fail closed).
 */
class PosLutStore
{
public:
    static constexpr char LUT_KEY[] = "ibs/posLUT";
    static constexpr char SWEEP_MARKER_KEY[] = "ibs/calPending";

    /**
     * @brief Construct the store.
     *
     * @param kv Key-value backend. Must outlive the store.
     */
    explicit PosLutStore(ILutKeyValueStore &kv);

    /**
     * @brief Read the saved LUT at boot.
     *
     * @param buf Destination for the packed LUT.
     * @param len Exact packed LUT size.
     * @return True if @p buf holds a full saved LUT that may be used. False if there is none, it is blocked by an
     *         unresolved sweep marker, or storage failed (fail closed).
     */
    bool loadAtBoot(uint8_t *buf, size_t len);

    /**
     * @brief Save the sweep marker. Call before the sweep moves the plunger.
     *
     * @return True if the marker is saved. False on a storage error: do not start the sweep.
     */
    bool beginSweep();

    /**
     * @brief Remove the sweep marker after a deliberate stop and read the trusted saved LUT again.
     *
     * @param buf Destination for the packed LUT.
     * @param len Exact packed LUT size.
     * @return `RESTORED` if @p buf holds the saved LUT, `NO_TRUSTED_LUT` if there is none or it is blocked, or
     *         `STORAGE_ERROR` (the marker then stays, so the LUT stays blocked at boot).
     */
    LutRestoreResult restoreAfterStop(uint8_t *buf, size_t len);

    /**
     * @brief Save the LUT of a passing sweep, then remove the sweep marker.
     *
     * @param data Packed LUT.
     * @param len Packed LUT size.
     * @return True if the LUT is saved. If only the marker removal fails, the LUT is used now but blocked at the
     *         next boot (fail closed).
     */
    bool commitPassed(const uint8_t *data, size_t len);

    /**
     * @brief Reject the saved LUT after a failed sweep: block it and delete it. The sweep marker stays.
     *
     * @return True if the LUT is deleted. False on a storage error (then a 1-byte invalid record is tried).
     */
    bool rejectSaved();

    /**
     * @brief Report whether the saved LUT is blocked until a new sweep passes.
     */
    bool isSavedLutBlocked() const;

private:
    ILutKeyValueStore &mKv;
    bool mBlocked = false;
};

#endif // POS_LUT_STORE_H
