#ifndef HISTORY_EXPORT_H
#define HISTORY_EXPORT_H

#include "IdsHistoryCodec.h"
#include <cstddef>
#include <cstdint>
#include <pump/HistoryTypes.h>

/**
 * @brief Runs the procedures of the IDD Record Access Control Point (IDS 3.9). No Bluetooth calls, no locking.
 *
 * It holds one page of the pump history at a time. Call `next()` to find out what to do.
 */
class HistoryExport
{
public:
    enum class Action : uint8_t
    {
        WAIT = 0U,    ///< Nothing to do, or the page is on its way.
        REQUEST_PAGE, ///< Ask the pump for the page from `firstSequence` on. Returned once.
        SEND_RECORD,  ///< Notify `packet`, then call `recordSent()`. Returned again until then.
        RESPOND       ///< Indicate `packet`. Returned once, the procedure ends with it.
    };

    struct Step
    {
        Action action{Action::WAIT};
        IdsPacket packet{};
        uint32_t firstSequence{0U};
    };

    /**
     * @brief Check whether a request answers with History Data, so the phone must have notifications switched on.
     *
     * @param request Bytes written by the phone.
     * @param length Number of bytes in @p request.
     * @return True if the answer uses the IDD History Data characteristic.
     */
    static bool usesHistoryData(const uint8_t *request, size_t length);

    /**
     * @brief Check whether a request is Abort Operation, the only one that is allowed while an export runs.
     *
     * @param request Bytes written by the phone.
     * @param length Number of bytes in @p request.
     * @return True for Abort Operation.
     */
    static bool isAbort(const uint8_t *request, size_t length);

    /**
     * @brief Start a request. It replaces a running export.
     *
     * @param request Bytes written by the phone.
     * @param length Number of bytes in @p request.
     */
    void start(const uint8_t *request, size_t length);

    /**
     * @brief Take over a page of the pump history. Ignored if it is not the one that is awaited.
     *
     * @param page Answer to `Action::REQUEST_PAGE`.
     */
    void onPage(const HistoryPage &page);

    /**
     * @brief Return what has to be done now.
     *
     * @return Next step.
     */
    Step next();

    /**
     * @brief Go on to the next record.
     */
    void recordSent();

    /**
     * @brief End a running export with "Procedure not completed".
     */
    void fail();

    /**
     * @brief Forget the request without a response.
     */
    void reset();

    /**
     * @brief Return whether a request still needs steps.
     *
     * @return True until the response was returned by `next()`.
     */
    bool isRunning() const
    {
        return mState != State::IDLE;
    }

private:
    enum class State : uint8_t
    {
        IDLE = 0U,
        NEED_PAGE,
        WAIT_FOR_PAGE,
        PAGE_READY,
        DONE
    };

    void respond(RecordAccessResponse code);
    void finish();
    bool loadRecords();

    State mState{State::IDLE};
    RecordAccessOpCode mOpCode{RecordAccessOpCode::REPORT_RECORDS};
    uint32_t mFirstNumber{0U};  ///< Lowest record number that the phone wants.
    uint32_t mNextSequence{0U}; ///< Entry that the next page starts with.
    uint32_t mRecordCount{0U};  ///< Sent or counted so far.
    size_t mEntryIndex{0U};     ///< In `mPage`.
    size_t mRecordIndex{0U};    ///< In `mRecords`.
    HistoryPage mPage{};
    ids_history_codec::Records mRecords{};
    IdsPacket mResponse{};
};

#endif // HISTORY_EXPORT_H
