#include <pump/insubox/posSensor/PosSensorMath.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>

namespace PosSensorMath
{
    namespace
    {
        struct FeatureVector
        {
            std::array<float, PosSensorReading::MAX_SENSORS * 2> values = {};
            uint8_t sensorCount = 0;
        };

        struct SegmentProjection
        {
            float t;
            float distSq;
        };

        constexpr float SCALED_ZERO = GAUSS_OFFSET * GAUSS_SCALE;
        constexpr float SOFT_NORM_R0_SCALED = SOFT_NORM_RADIUS_GAUSS * GAUSS_SCALE;
        static_assert(SOFT_NORM_R0_SCALED > 0.0f, "Soft normalization radius must be positive");

        bool hasValidSensorCount(uint8_t count)
        {
            return (count >= 1U && count <= PosSensorReading::MAX_SENSORS);
        }

        bool isZeroReading(const PosSensorReading &r)
        {
            if (!hasValidSensorCount(r.sensorCount))
            {
                return true;
            }
            for (size_t i = 0; i < r.sensorCount; ++i)
            {
                if (r.sensors[i].x != 0U || r.sensors[i].z != 0U)
                {
                    return false;
                }
            }
            return true;
        }

        FeatureVector toFeatureVector(const PosSensorReading &r)
        {
            FeatureVector vec = {};
            if (!hasValidSensorCount(r.sensorCount))
            {
                return vec;
            }
            vec.sensorCount = r.sensorCount;

            for (size_t i = 0; i < r.sensorCount; ++i)
            {
                const float bx = static_cast<float>(r.sensors[i].x) - SCALED_ZERO;
                const float bz = static_cast<float>(r.sensors[i].z) - SCALED_ZERO;
                const float denom = std::sqrt(bx * bx + bz * bz) + SOFT_NORM_R0_SCALED;
                if (std::isfinite(denom) && denom > 0.0f)
                {
                    vec.values[2 * i] = bx / denom;
                    vec.values[2 * i + 1] = bz / denom;
                }
            }
            return vec;
        }

        float featureDistanceSquared(const FeatureVector &a, const FeatureVector &b)
        {
            if (!hasValidSensorCount(a.sensorCount) || a.sensorCount != b.sensorCount)
            {
                return std::numeric_limits<float>::max();
            }

            float distSq = 0.0f;
            const size_t dims = static_cast<size_t>(a.sensorCount) * 2U;
            for (size_t i = 0; i < dims; ++i)
            {
                const float d = a.values[i] - b.values[i];
                distSq += d * d;
            }

            if (!std::isfinite(distSq) || distSq < 0.0f)
            {
                return std::numeric_limits<float>::max();
            }
            return distSq;
        }

        uint16_t smoothChannel(uint16_t prev, uint16_t curr, uint16_t next)
        {
            constexpr float CENTER_WEIGHT = 0.4f;
            constexpr float SIDE_WEIGHT = (1.0f - CENTER_WEIGHT) / 2.0f;
            float blended = prev * SIDE_WEIGHT + curr * CENTER_WEIGHT + next * SIDE_WEIGHT;
            if (!std::isfinite(blended))
            {
                return curr;
            }
            blended = std::clamp(blended, 0.0f, static_cast<float>(SCALED_MAX));
            return static_cast<uint16_t>(std::lround(blended));
        }

        SegmentProjection projectOntoSegment(const FeatureVector &a, const FeatureVector &b, const FeatureVector &p)
        {
            if (!hasValidSensorCount(a.sensorCount) || a.sensorCount != b.sensorCount || a.sensorCount != p.sensorCount)
            {
                return {0.0f, std::numeric_limits<float>::max()};
            }

            const size_t dims = static_cast<size_t>(a.sensorCount) * 2U;
            float lenSq = 0.0f;
            float dot = 0.0f;
            for (size_t i = 0; i < dims; ++i)
            {
                const float v = b.values[i] - a.values[i];
                const float w = p.values[i] - a.values[i];
                lenSq += v * v;
                dot += w * v;
            }

            float t = 0.0f;
            if (lenSq > 0.0f)
            {
                const float rawT = dot / lenSq;
                t = std::isfinite(rawT) ? std::clamp(rawT, 0.0f, 1.0f) : 0.0f;
            }

            float distSq = 0.0f;
            for (size_t i = 0; i < dims; ++i)
            {
                const float v = b.values[i] - a.values[i];
                const float w = p.values[i] - a.values[i];
                const float d = w - t * v;
                distSq += d * d;
            }

            if (!std::isfinite(distSq) || distSq < 0.0f)
            {
                distSq = std::numeric_limits<float>::max();
            }

            return {t, distSq};
        }
    } // namespace

    bool isValidReading(const PosSensorReading &reading)
    {
        if (!hasValidSensorCount(reading.sensorCount))
        {
            return false;
        }
        for (size_t i = 0; i < reading.sensorCount; ++i)
        {
            if (reading.sensors[i].x > SCALED_MAX || reading.sensors[i].z > SCALED_MAX)
            {
                return false;
            }
        }
        return true;
    }

    uint16_t transformGaussToScaled(int32_t val1, int32_t val2)
    {
        const float gauss =
            static_cast<float>(val1) + static_cast<float>(val2) / static_cast<float>(MICRO_GAUSS_PER_GAUSS);
        float scaled = (gauss + GAUSS_OFFSET) * GAUSS_SCALE;
        if (!std::isfinite(scaled))
        {
            return 0;
        }
        scaled = std::clamp(scaled, 0.0f, static_cast<float>(SCALED_MAX));
        return static_cast<uint16_t>(std::lround(scaled));
    }

    std::optional<float> sensorDistanceSquared(const PosSensorReading &a, const PosSensorReading &b)
    {
        if (!hasValidSensorCount(a.sensorCount) || a.sensorCount != b.sensorCount)
        {
            return std::nullopt;
        }

        float distSq = 0.0f;
        for (size_t i = 0; i < a.sensorCount; ++i)
        {
            const float dx = static_cast<float>(a.sensors[i].x) - static_cast<float>(b.sensors[i].x);
            const float dz = static_cast<float>(a.sensors[i].z) - static_cast<float>(b.sensors[i].z);
            distSq += dx * dx + dz * dz;
        }

        if (!std::isfinite(distSq) || distSq < 0.0f)
        {
            return std::nullopt;
        }
        return distSq;
    }

    std::optional<float> sensorDistance(const PosSensorReading &a, const PosSensorReading &b)
    {
        const auto distSq = sensorDistanceSquared(a, b);
        if (!distSq.has_value())
        {
            return std::nullopt;
        }
        const float dist = std::sqrt(*distSq);
        if (!std::isfinite(dist) || dist < 0.0f)
        {
            return std::nullopt;
        }
        return dist;
    }

    bool smoothLUT(PosSensorReading *lut, size_t size)
    {
        if (lut == nullptr || size < 2U)
        {
            return false;
        }

        const uint8_t expectedCount = lut[0].sensorCount;
        if (!hasValidSensorCount(expectedCount))
        {
            return false;
        }

        for (size_t i = 0; i < size; ++i)
        {
            if (lut[i].sensorCount != expectedCount || !isValidReading(lut[i]) || isZeroReading(lut[i]))
            {
                return false;
            }
        }

        // Preserve unshifted endpoints (0 and size - 1); apply symmetric kernel to interior points
        PosSensorReading prevOriginal = lut[0];
        for (size_t i = 1; i + 1 < size; ++i)
        {
            const PosSensorReading currOriginal = lut[i];
            const PosSensorReading &nextOriginal = lut[i + 1];
            for (size_t s = 0; s < expectedCount; ++s)
            {
                lut[i].sensors[s].x =
                    smoothChannel(prevOriginal.sensors[s].x, currOriginal.sensors[s].x, nextOriginal.sensors[s].x);
                lut[i].sensors[s].z =
                    smoothChannel(prevOriginal.sensors[s].z, currOriginal.sensors[s].z, nextOriginal.sensors[s].z);
            }
            prevOriginal = currOriginal;
        }

        return !isZeroReading(lut[0]) && !isZeroReading(lut[size - 1]);
    }

    bool packLUT(const PosSensorReading *lut, size_t lutEntries, uint8_t sensorCount, uint8_t *outBuf,
                 size_t outBufSize)
    {
        if (lut == nullptr || outBuf == nullptr || lutEntries < 2U || !hasValidSensorCount(sensorCount))
        {
            return false;
        }

        const size_t requiredBytes = packedLutByteSize(lutEntries, sensorCount);
        if (outBufSize < requiredBytes)
        {
            return false;
        }

        outBuf[0] = sensorCount;
        size_t offset = 1U;
        const size_t entryBytes = static_cast<size_t>(sensorCount) * sizeof(MagAxisPair);
        for (size_t i = 0; i < lutEntries; ++i)
        {
            if (lut[i].sensorCount != sensorCount || !isValidReading(lut[i]) || isZeroReading(lut[i]))
            {
                return false;
            }
            std::memcpy(outBuf + offset, lut[i].sensors.data(), entryBytes);
            offset += entryBytes;
        }
        return true;
    }

    bool unpackLUT(const uint8_t *inBuf, size_t inBufSize, uint8_t expectedSensorCount, PosSensorReading *lut,
                   size_t lutEntries)
    {
        if (inBuf == nullptr || lut == nullptr || lutEntries < 2U || !hasValidSensorCount(expectedSensorCount))
        {
            return false;
        }

        const size_t expectedBytes = packedLutByteSize(lutEntries, expectedSensorCount);
        if (inBufSize != expectedBytes || inBuf[0] != expectedSensorCount)
        {
            return false;
        }

        size_t offset = 1U;
        const size_t entryBytes = static_cast<size_t>(expectedSensorCount) * sizeof(MagAxisPair);
        for (size_t i = 0; i < lutEntries; ++i)
        {
            PosSensorReading entry = {};
            entry.sensorCount = expectedSensorCount;
            std::memcpy(entry.sensors.data(), inBuf + offset, entryBytes);
            offset += entryBytes;

            if (!isValidReading(entry) || isZeroReading(entry))
            {
                return false;
            }
            lut[i] = entry;
        }
        return true;
    }

    std::optional<float> interpolateLUTPosition(const PosSensorReading *lut, size_t size,
                                                const PosSensorReading &sample)
    {
        if (lut == nullptr || size < 2U || !isValidReading(sample))
        {
            return std::nullopt;
        }

        const uint8_t expectedCount = sample.sensorCount;
        const FeatureVector sampleFeat = toFeatureVector(sample);

        size_t nearestIndex = size;
        float nearestDistSq = std::numeric_limits<float>::max();
        for (size_t i = 0; i < size; ++i)
        {
            if (lut[i].sensorCount != expectedCount)
            {
                return std::nullopt;
            }
            const float distSq = featureDistanceSquared(sampleFeat, toFeatureVector(lut[i]));
            if (distSq < nearestDistSq)
            {
                nearestDistSq = distSq;
                nearestIndex = i;
            }
        }

        if (nearestIndex >= size)
        {
            return std::nullopt;
        }

        const FeatureVector nearestFeat = toFeatureVector(lut[nearestIndex]);
        float bestPos = static_cast<float>(nearestIndex);
        float bestDistSq = std::numeric_limits<float>::max();

        if (nearestIndex > 0U)
        {
            const SegmentProjection left =
                projectOntoSegment(toFeatureVector(lut[nearestIndex - 1]), nearestFeat, sampleFeat);
            bestDistSq = left.distSq;
            bestPos = static_cast<float>(nearestIndex - 1) + left.t;
        }

        if (nearestIndex + 1U < size)
        {
            const SegmentProjection right =
                projectOntoSegment(nearestFeat, toFeatureVector(lut[nearestIndex + 1]), sampleFeat);
            if (right.distSq < bestDistSq)
            {
                bestPos = static_cast<float>(nearestIndex) + right.t;
            }
        }

        if (!std::isfinite(bestPos) || bestPos < 0.0f || bestPos > static_cast<float>(size - 1))
        {
            return std::nullopt;
        }
        return bestPos;
    }
} // namespace PosSensorMath
