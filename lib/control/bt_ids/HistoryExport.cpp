#include "HistoryExport.h"

#include <zephyr/sys/byteorder.h>

namespace
{
    constexpr uint8_t FILTER_SEQUENCE_NUMBER = 0x0FU;
    constexpr size_t HEADER_LENGTH = 2U; // Op code and operator
    constexpr size_t ALL_RECORDS_LENGTH = HEADER_LENGTH + 1U;
    constexpr size_t GREATER_OR_EQUAL_LENGTH = ALL_RECORDS_LENGTH + sizeof(uint32_t);

    bool hasOpCode(const uint8_t *request, size_t length, RecordAccessOpCode opCode)
    {
        return request != nullptr && length > 0U && request[0] == static_cast<uint8_t>(opCode);
    }

    /// Check a request for records (IDS 3.9.3) and read the lowest number that is wanted.
    RecordAccessResponse parseFilter(const uint8_t *request, size_t length, uint32_t &firstNumber)
    {
        const auto recordOperator = static_cast<RecordAccessOperator>(request[1]);
        if (recordOperator == RecordAccessOperator::NONE)
        {
            return RecordAccessResponse::INVALID_OPERATOR;
        }
        const bool isAll = recordOperator == RecordAccessOperator::ALL_RECORDS;
        if (!isAll && recordOperator != RecordAccessOperator::GREATER_OR_EQUAL)
        {
            return RecordAccessResponse::OPERATOR_NOT_SUPPORTED;
        }
        if (length > HEADER_LENGTH && request[HEADER_LENGTH] != FILTER_SEQUENCE_NUMBER)
        {
            return RecordAccessResponse::OPERAND_NOT_SUPPORTED;
        }
        if (length != (isAll ? ALL_RECORDS_LENGTH : GREATER_OR_EQUAL_LENGTH))
        {
            return RecordAccessResponse::INVALID_OPERAND;
        }
        firstNumber = isAll ? 0U : sys_get_le32(&request[ALL_RECORDS_LENGTH]);
        return RecordAccessResponse::SUCCESS;
    }
} // namespace

bool HistoryExport::usesHistoryData(const uint8_t *request, size_t length)
{
    return hasOpCode(request, length, RecordAccessOpCode::REPORT_RECORDS);
}

bool HistoryExport::isAbort(const uint8_t *request, size_t length)
{
    return hasOpCode(request, length, RecordAccessOpCode::ABORT);
}

void HistoryExport::start(const uint8_t *request, size_t length)
{
    reset();
    if (request == nullptr || length < HEADER_LENGTH)
    {
        return;
    }
    mOpCode = static_cast<RecordAccessOpCode>(request[0]);
    if (mOpCode == RecordAccessOpCode::ABORT)
    {
        const bool hasOperator = request[1] != static_cast<uint8_t>(RecordAccessOperator::NONE);
        const auto operandCheck =
            (length == HEADER_LENGTH) ? RecordAccessResponse::SUCCESS : RecordAccessResponse::INVALID_OPERAND;
        respond(hasOperator ? RecordAccessResponse::INVALID_OPERATOR : operandCheck);
        return;
    }
    if (mOpCode != RecordAccessOpCode::REPORT_RECORDS && mOpCode != RecordAccessOpCode::REPORT_NUMBER_OF_RECORDS)
    {
        respond(RecordAccessResponse::OP_CODE_NOT_SUPPORTED);
        return;
    }
    const RecordAccessResponse check = parseFilter(request, length, mFirstNumber);
    if (check != RecordAccessResponse::SUCCESS)
    {
        respond(check);
        return;
    }
    mNextSequence = mFirstNumber / ids_history_codec::NUMBERS_PER_ENTRY;
    mState = State::NEED_PAGE;
}

void HistoryExport::onPage(const HistoryPage &page)
{
    if (mState != State::WAIT_FOR_PAGE || page.firstSequence != mNextSequence)
    {
        return;
    }
    if (!page.valid || page.count > page.entries.size())
    {
        fail();
        return;
    }
    if (page.count == 0U)
    {
        finish();
        return;
    }
    mPage = page;
    mEntryIndex = 0U;
    mRecordIndex = 0U;
    mRecords = ids_history_codec::encode(mPage.entries[0]);
    mState = State::PAGE_READY;
}

HistoryExport::Step HistoryExport::next()
{
    Step step{};
    if (mState == State::PAGE_READY && !loadRecords())
    {
        mNextSequence = mPage.entries[mPage.count - 1U].sequence + 1U;
        mState = State::NEED_PAGE;
    }
    switch (mState)
    {
    case State::NEED_PAGE:
        step.action = Action::REQUEST_PAGE;
        step.firstSequence = mNextSequence;
        mState = State::WAIT_FOR_PAGE;
        break;
    case State::PAGE_READY:
        step.action = Action::SEND_RECORD;
        step.packet = mRecords.packets[mRecordIndex];
        break;
    case State::DONE:
        step.action = Action::RESPOND;
        step.packet = mResponse;
        mState = State::IDLE;
        break;
    default:
        break;
    }
    return step;
}

bool HistoryExport::loadRecords()
{
    // At most one page: 16 entries of 3 records
    while (mEntryIndex < mPage.count)
    {
        const uint32_t firstNumber = mPage.entries[mEntryIndex].sequence * ids_history_codec::NUMBERS_PER_ENTRY;
        for (; mRecordIndex < mRecords.count; ++mRecordIndex)
        {
            if (firstNumber + mRecordIndex < mFirstNumber)
            {
                continue;
            }
            if (mOpCode == RecordAccessOpCode::REPORT_RECORDS)
            {
                return true;
            }
            ++mRecordCount;
        }
        mRecordIndex = 0U;
        ++mEntryIndex;
        if (mEntryIndex < mPage.count)
        {
            mRecords = ids_history_codec::encode(mPage.entries[mEntryIndex]);
        }
    }
    return false;
}

void HistoryExport::recordSent()
{
    if (mState == State::PAGE_READY)
    {
        ++mRecordIndex;
        ++mRecordCount;
    }
}

void HistoryExport::finish()
{
    if (mOpCode == RecordAccessOpCode::REPORT_NUMBER_OF_RECORDS)
    {
        mResponse = {};
        mResponse.add8(static_cast<uint8_t>(RecordAccessOpCode::NUMBER_OF_RECORDS_RESPONSE));
        mResponse.add8(static_cast<uint8_t>(RecordAccessOperator::NONE));
        mResponse.add32(mRecordCount);
        mState = State::DONE;
        return;
    }
    respond((mRecordCount > 0U) ? RecordAccessResponse::SUCCESS : RecordAccessResponse::NO_RECORDS_FOUND);
}

void HistoryExport::respond(RecordAccessResponse code)
{
    mResponse = {};
    mResponse.add8(static_cast<uint8_t>(RecordAccessOpCode::RESPONSE_CODE));
    mResponse.add8(static_cast<uint8_t>(RecordAccessOperator::NONE));
    mResponse.add8(static_cast<uint8_t>(mOpCode));
    mResponse.add8(static_cast<uint8_t>(code));
    mState = State::DONE;
}

void HistoryExport::fail()
{
    if (isRunning())
    {
        respond(RecordAccessResponse::PROCEDURE_NOT_COMPLETED);
    }
}

void HistoryExport::reset()
{
    mState = State::IDLE;
    mFirstNumber = 0U;
    mNextSequence = 0U;
    mRecordCount = 0U;
}
