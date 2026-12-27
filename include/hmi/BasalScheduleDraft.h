#ifndef BASAL_SCHEDULE_DRAFT_H
#define BASAL_SCHEDULE_DRAFT_H

#include <cmath>
#include <cstdint>
#include <optional>
#include <pump/SafetyTypes.h>

/**
 * @brief Pure C++ editable 24-hour basal schedule draft using 1-hour increments (`00:00`..`23:00`).
 *
 * @details Keeps user edits isolated from the live `BasalProfile` until explicitly saved, enforces
 * sorted unique hourly boundaries with segment 0 anchored at `00:00`, and computes Total Daily Basal.
 * If loaded from a valid minute-resolution profile (e.g. configured via BLE), all segments are preserved
 * verbatim and the draft enters read-only mode so sub-hour boundaries are never silently discarded.
 */
class BasalScheduleDraft
{
public:
    static constexpr uint8_t MAX_SEGMENTS = BasalProfile::MAX_SEGMENTS;
    static constexpr uint8_t HOURS_PER_DAY = 24U;
    static constexpr uint16_t MINUTES_PER_HOUR = 60U;
    static constexpr uint16_t MINUTES_PER_DAY = BasalProfile::MINUTES_PER_DAY;

    /**
     * @brief Construct a draft initialized with a single `00:00` segment at `0.00 U/h`.
     */
    BasalScheduleDraft()
    {
        resetToDefault();
    }

    /**
     * @brief Reset the draft to a single editable `00:00` segment at `0.00 U/h`.
     */
    void resetToDefault()
    {
        mProfile = BasalProfile{};
        mProfile.segmentCount = 1U;
        mProfile.segments[0] = BasalSegment{0U, 0.0f};
        mReadOnly = false;
    }

    /**
     * @brief Load a live `BasalProfile` into the draft.
     *
     * @details Hourly profiles (`startMinuteOfDay % 60 == 0`) load in editable mode. Profiles containing
     * any sub-hour boundary are preserved verbatim in read-only mode (`isReadOnly() == true`) so no
     * therapy segments are ever silently rounded or dropped.
     *
     * @param profile Source basal profile (falls back to a single `00:00 = 0.00 U/h` segment if empty).
     */
    void loadFrom(const BasalProfile &profile)
    {
        mProfile = BasalProfile{};
        mReadOnly = false;

        const uint8_t count = (profile.segmentCount <= MAX_SEGMENTS) ? profile.segmentCount : MAX_SEGMENTS;
        for (uint8_t i = 0U; i < count; ++i)
        {
            const BasalSegment &src = profile.segments[i];
            if (src.startMinuteOfDay >= MINUTES_PER_DAY || !std::isfinite(src.rateUph) || src.rateUph < 0.0f)
            {
                continue;
            }
            if ((src.startMinuteOfDay % MINUTES_PER_HOUR) != 0U)
            {
                mReadOnly = true;
            }
            insertRawSegment(src.startMinuteOfDay, src.rateUph);
        }

        if (mProfile.segmentCount == 0U)
        {
            resetToDefault();
            return;
        }

        if (mProfile.segments[0].startMinuteOfDay != 0U)
        {
            const float firstRate = mProfile.segments[0].rateUph;
            if (mProfile.segmentCount < MAX_SEGMENTS)
            {
                insertRawSegment(0U, firstRate);
            }
            else
            {
                mProfile.segments[0].startMinuteOfDay = 0U;
            }
        }
    }

    /**
     * @brief Return whether the draft is read-only (e.g. contains minute-resolution BLE segments).
     *
     * @return True if editing is disabled to preserve non-hourly boundaries, false if editable.
     */
    bool isReadOnly() const
    {
        return mReadOnly;
    }

    /**
     * @brief Return the underlying `BasalProfile` representation.
     *
     * @return Const reference to the draft's `BasalProfile`.
     */
    const BasalProfile &profile() const
    {
        return mProfile;
    }

    /**
     * @brief Return the number of segments currently in the draft.
     *
     * @return Segment count (`1..24`).
     */
    uint8_t segmentCount() const
    {
        return mProfile.segmentCount;
    }

    /**
     * @brief Return the start minute of day (`0..1439`) of segment @p index.
     *
     * @param index Segment index (`0..segmentCount()-1`).
     * @return Start minute of day, or `0` if out of range.
     */
    uint16_t segmentStartMinute(uint8_t index) const
    {
        if (index >= mProfile.segmentCount)
        {
            return 0U;
        }
        return mProfile.segments[index].startMinuteOfDay;
    }

    /**
     * @brief Return the exclusive end minute of day (`1..1440`) of segment @p index.
     *
     * @param index Segment index (`0..segmentCount()-1`).
     * @return Next segment's start minute, or `1440` for the final segment.
     */
    uint16_t segmentEndMinute(uint8_t index) const
    {
        if (index >= mProfile.segmentCount)
        {
            return MINUTES_PER_DAY;
        }
        if (index + 1U < mProfile.segmentCount)
        {
            return mProfile.segments[index + 1U].startMinuteOfDay;
        }
        return MINUTES_PER_DAY;
    }

    /**
     * @brief Return the start hour (`0..23`) of segment @p index.
     *
     * @param index Segment index (`0..segmentCount()-1`).
     * @return Start hour in `0..23`, or `0` if out of range.
     */
    uint8_t segmentStartHour(uint8_t index) const
    {
        return static_cast<uint8_t>(segmentStartMinute(index) / MINUTES_PER_HOUR);
    }

    /**
     * @brief Return the exclusive end hour (`1..24`) of segment @p index.
     *
     * @param index Segment index (`0..segmentCount()-1`).
     * @return Next segment's start hour, or `24` for the final segment.
     */
    uint8_t segmentEndHour(uint8_t index) const
    {
        return static_cast<uint8_t>(segmentEndMinute(index) / MINUTES_PER_HOUR);
    }

    /**
     * @brief Return the basal rate in U/h of segment @p index.
     *
     * @param index Segment index (`0..segmentCount()-1`).
     * @return Segment basal rate in U/h, or `0.0f` if out of range.
     */
    float segmentRateUph(uint8_t index) const
    {
        if (index >= mProfile.segmentCount)
        {
            return 0.0f;
        }
        return mProfile.segments[index].rateUph;
    }

    /**
     * @brief Check whether @p startHour is already used by any segment (optionally ignoring @p ignoreIndex).
     *
     * @param startHour Hour in `0..23` to check.
     * @param ignoreIndex Segment index to exclude from the check (defaults to none).
     * @return True if another segment already starts at @p startHour.
     */
    bool hasStartHour(uint8_t startHour, uint8_t ignoreIndex = MAX_SEGMENTS) const
    {
        if (startHour >= HOURS_PER_DAY)
        {
            return false;
        }
        const uint16_t minute = static_cast<uint16_t>(startHour * MINUTES_PER_HOUR);
        for (uint8_t i = 0U; i < mProfile.segmentCount; ++i)
        {
            if (i != ignoreIndex && mProfile.segments[i].startMinuteOfDay == minute)
            {
                return true;
            }
        }
        return false;
    }

    /**
     * @brief Insert a new hourly segment at @p startHour while keeping segments strictly sorted.
     *
     * @param startHour Start hour (`0..23`), must not duplicate an existing segment.
     * @param rateUph Non-negative finite basal rate in U/h.
     * @param insertedIndex Optional output receiving the inserted segment's index.
     * @return True if inserted, false if read-only, full, duplicate, or invalid.
     */
    bool addSegment(uint8_t startHour, float rateUph, uint8_t *insertedIndex = nullptr)
    {
        if (mReadOnly || mProfile.segmentCount >= MAX_SEGMENTS || startHour >= HOURS_PER_DAY ||
            !std::isfinite(rateUph) || rateUph < 0.0f || hasStartHour(startHour))
        {
            return false;
        }
        return insertRawSegment(static_cast<uint16_t>(startHour * MINUTES_PER_HOUR), rateUph, insertedIndex);
    }

    /**
     * @brief Update an existing segment's start hour and rate, re-sorting if its hour changed.
     *
     * @param index Existing segment index (`0..segmentCount()-1`). Segment 0 must remain at hour `0`.
     * @param startHour New start hour (`0..23`), must not collide with another segment.
     * @param rateUph Non-negative finite basal rate in U/h.
     * @param newIndex Optional output receiving the segment's post-sort index.
     * @return True if updated, false if read-only, invalid, or collides with another segment.
     */
    bool updateSegment(uint8_t index, uint8_t startHour, float rateUph, uint8_t *newIndex = nullptr)
    {
        if (mReadOnly || index >= mProfile.segmentCount || startHour >= HOURS_PER_DAY || !std::isfinite(rateUph) ||
            rateUph < 0.0f)
        {
            return false;
        }
        if ((index == 0U && startHour != 0U) || (index != 0U && startHour == 0U))
        {
            return false;
        }
        if (hasStartHour(startHour, index))
        {
            return false;
        }

        const uint16_t minute = static_cast<uint16_t>(startHour * MINUTES_PER_HOUR);
        mProfile.segments[index] = BasalSegment{minute, rateUph};

        // Re-sort bounded array (at most 24 segments) and track the moved element's index.
        uint8_t tracked = index;
        while (tracked > 0U &&
               mProfile.segments[tracked].startMinuteOfDay < mProfile.segments[tracked - 1U].startMinuteOfDay)
        {
            const BasalSegment tmp = mProfile.segments[tracked];
            mProfile.segments[tracked] = mProfile.segments[tracked - 1U];
            mProfile.segments[tracked - 1U] = tmp;
            --tracked;
        }
        while (tracked + 1U < mProfile.segmentCount &&
               mProfile.segments[tracked].startMinuteOfDay > mProfile.segments[tracked + 1U].startMinuteOfDay)
        {
            const BasalSegment tmp = mProfile.segments[tracked];
            mProfile.segments[tracked] = mProfile.segments[tracked + 1U];
            mProfile.segments[tracked + 1U] = tmp;
            ++tracked;
        }

        if (newIndex != nullptr)
        {
            *newIndex = tracked;
        }
        return true;
    }

    /**
     * @brief Delete segment @p index (disallowed when read-only, for segment 0, or when only 1 segment remains).
     *
     * @param index Segment index to remove (`1..segmentCount()-1`).
     * @return True if deleted, false if not deletable.
     */
    bool deleteSegment(uint8_t index)
    {
        if (mReadOnly || index == 0U || index >= mProfile.segmentCount || mProfile.segmentCount <= 1U)
        {
            return false;
        }
        for (uint8_t i = index; i + 1U < mProfile.segmentCount; ++i)
        {
            mProfile.segments[i] = mProfile.segments[i + 1U];
        }
        --mProfile.segmentCount;
        mProfile.segments[mProfile.segmentCount] = BasalSegment{};
        return true;
    }

    /**
     * @brief Suggest an unused start hour in the midpoint of the largest current gap.
     *
     * @return Suggested unused hour (`1..23`), or `std::nullopt` if read-only or all 24 hours are occupied.
     */
    std::optional<uint8_t> nextAvailableHour() const
    {
        if (mReadOnly || mProfile.segmentCount >= MAX_SEGMENTS || mProfile.segmentCount == 0U)
        {
            return std::nullopt;
        }

        uint8_t bestGap = 0U;
        uint8_t bestStart = 0U;
        for (uint8_t i = 0U; i < mProfile.segmentCount; ++i)
        {
            const uint8_t start = segmentStartHour(i);
            const uint8_t end = segmentEndHour(i);
            const uint8_t gap = (end > start) ? static_cast<uint8_t>(end - start) : 0U;
            if (gap > bestGap)
            {
                bestGap = gap;
                bestStart = start;
            }
        }

        if (bestGap < 2U)
        {
            return std::nullopt;
        }
        return static_cast<uint8_t>(bestStart + (bestGap / 2U));
    }

    /**
     * @brief Compute exact Total Daily Basal (TDB) in insulin units across all 1440 minutes of the day.
     *
     * @return Total daily basal in Units.
     */
    float totalDailyBasalUnits() const
    {
        float total = 0.0f;
        for (uint8_t i = 0U; i < mProfile.segmentCount; ++i)
        {
            const uint16_t startMin = segmentStartMinute(i);
            const uint16_t endMin = segmentEndMinute(i);
            const uint16_t durationMin = (endMin > startMin) ? static_cast<uint16_t>(endMin - startMin) : 0U;
            total += mProfile.segments[i].rateUph * (static_cast<float>(durationMin) / 60.0f);
        }
        return total;
    }

    /**
     * @brief Validate the draft against `BasalProfile::isValid`.
     *
     * @param maxBasalRateUph Maximum permitted basal rate in U/h.
     * @return True if valid, false otherwise.
     */
    bool isValid(float maxBasalRateUph = SafetyLimits::HARD_MAX_BASAL_RATE_UPH) const
    {
        return mProfile.isValid(maxBasalRateUph);
    }

    /**
     * @brief Compare the draft against a live `BasalProfile` to detect unsaved edits.
     *
     * @param live Live basal profile from the pump snapshot.
     * @return True if any segment count, boundary, or rate differs.
     */
    bool isDirty(const BasalProfile &live) const
    {
        if (mProfile.segmentCount != live.segmentCount)
        {
            return true;
        }
        for (uint8_t i = 0U; i < mProfile.segmentCount; ++i)
        {
            if (mProfile.segments[i].startMinuteOfDay != live.segments[i].startMinuteOfDay)
            {
                return true;
            }
            if (std::fabs(mProfile.segments[i].rateUph - live.segments[i].rateUph) > 0.0005f)
            {
                return true;
            }
        }
        return false;
    }

private:
    BasalProfile mProfile{};
    bool mReadOnly{false};

    bool insertRawSegment(uint16_t startMinute, float rateUph, uint8_t *insertedIndex = nullptr)
    {
        if (mProfile.segmentCount >= MAX_SEGMENTS || startMinute >= MINUTES_PER_DAY)
        {
            return false;
        }
        for (uint8_t i = 0U; i < mProfile.segmentCount; ++i)
        {
            if (mProfile.segments[i].startMinuteOfDay == startMinute)
            {
                return false;
            }
        }
        uint8_t pos = mProfile.segmentCount;
        for (uint8_t i = 0U; i < mProfile.segmentCount; ++i)
        {
            if (startMinute < mProfile.segments[i].startMinuteOfDay)
            {
                pos = i;
                break;
            }
        }
        for (uint8_t i = mProfile.segmentCount; i > pos; --i)
        {
            mProfile.segments[i] = mProfile.segments[i - 1U];
        }
        mProfile.segments[pos] = BasalSegment{startMinute, rateUph};
        ++mProfile.segmentCount;
        if (insertedIndex != nullptr)
        {
            *insertedIndex = pos;
        }
        return true;
    }
};

#endif // BASAL_SCHEDULE_DRAFT_H
