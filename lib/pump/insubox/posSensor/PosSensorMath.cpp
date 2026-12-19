#include <pump/insubox/posSensor/PosSensorMath.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace PosSensorMath
{
    namespace
    {
        struct FeatureVector
        {
            float x1;
            float z1;
            float x2;
            float z2;
        };

        struct SegmentProjection
        {
            float t;
            float distSq;
        };

        constexpr float SCALED_ZERO = GAUSS_OFFSET * GAUSS_SCALE;
        constexpr float SOFT_NORM_R0_SCALED = SOFT_NORM_RADIUS_GAUSS * GAUSS_SCALE;
        static_assert(SOFT_NORM_R0_SCALED > 0.0f, "Soft normalization radius must be positive");

        bool isZeroReading(const PosSensorReading &r)
        {
            return (r.x1 == 0 && r.z1 == 0 && r.x2 == 0 && r.z2 == 0);
        }

        FeatureVector toFeatureVector(const PosSensorReading &r)
        {
            const float bx1 = static_cast<float>(r.x1) - SCALED_ZERO;
            const float bz1 = static_cast<float>(r.z1) - SCALED_ZERO;
            const float bx2 = static_cast<float>(r.x2) - SCALED_ZERO;
            const float bz2 = static_cast<float>(r.z2) - SCALED_ZERO;

            const float denom1 = std::sqrt(bx1 * bx1 + bz1 * bz1) + SOFT_NORM_R0_SCALED;
            const float denom2 = std::sqrt(bx2 * bx2 + bz2 * bz2) + SOFT_NORM_R0_SCALED;

            FeatureVector vec = {0.0f, 0.0f, 0.0f, 0.0f};
            if (std::isfinite(denom1) && denom1 > 0.0f)
            {
                vec.x1 = bx1 / denom1;
                vec.z1 = bz1 / denom1;
            }
            if (std::isfinite(denom2) && denom2 > 0.0f)
            {
                vec.x2 = bx2 / denom2;
                vec.z2 = bz2 / denom2;
            }
            return vec;
        }

        float featureDistanceSquared(const FeatureVector &a, const FeatureVector &b)
        {
            const float dx1 = a.x1 - b.x1;
            const float dz1 = a.z1 - b.z1;
            const float dx2 = a.x2 - b.x2;
            const float dz2 = a.z2 - b.z2;
            const float distSq = dx1 * dx1 + dz1 * dz1 + dx2 * dx2 + dz2 * dz2;
            if (!std::isfinite(distSq))
            {
                return std::numeric_limits<float>::max();
            }
            if (distSq < 0.0f)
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
            const float vx1 = b.x1 - a.x1;
            const float vz1 = b.z1 - a.z1;
            const float vx2 = b.x2 - a.x2;
            const float vz2 = b.z2 - a.z2;

            const float wx1 = p.x1 - a.x1;
            const float wz1 = p.z1 - a.z1;
            const float wx2 = p.x2 - a.x2;
            const float wz2 = p.z2 - a.z2;

            const float lenSq = vx1 * vx1 + vz1 * vz1 + vx2 * vx2 + vz2 * vz2;
            float t = 0.0f;
            if (lenSq > 0.0f)
            {
                const float dot = wx1 * vx1 + wz1 * vz1 + wx2 * vx2 + wz2 * vz2;
                const float rawT = dot / lenSq;
                t = std::isfinite(rawT) ? std::clamp(rawT, 0.0f, 1.0f) : 0.0f;
            }

            const float dx1 = wx1 - t * vx1;
            const float dz1 = wz1 - t * vz1;
            const float dx2 = wx2 - t * vx2;
            const float dz2 = wz2 - t * vz2;
            float distSq = dx1 * dx1 + dz1 * dz1 + dx2 * dx2 + dz2 * dz2;
            if (!std::isfinite(distSq) || distSq < 0.0f)
            {
                distSq = std::numeric_limits<float>::max();
            }

            return {t, distSq};
        }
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

    float sensorDistanceSquared(const PosSensorReading &a, const PosSensorReading &b)
    {
        const float dx1 = static_cast<float>(a.x1) - static_cast<float>(b.x1);
        const float dz1 = static_cast<float>(a.z1) - static_cast<float>(b.z1);
        const float dx2 = static_cast<float>(a.x2) - static_cast<float>(b.x2);
        const float dz2 = static_cast<float>(a.z2) - static_cast<float>(b.z2);
        const float distSq = dx1 * dx1 + dz1 * dz1 + dx2 * dx2 + dz2 * dz2;
        if (!std::isfinite(distSq) || distSq < 0.0f)
        {
            return 0.0f;
        }
        return distSq;
    }

    float sensorDistance(const PosSensorReading &a, const PosSensorReading &b)
    {
        const float distSq = sensorDistanceSquared(a, b);
        const float dist = std::sqrt(distSq);
        if (!std::isfinite(dist) || dist < 0.0f)
        {
            return 0.0f;
        }
        return dist;
    }

    bool smoothLUT(PosSensorReading *lut, size_t size)
    {
        if (lut == nullptr || size < 2)
        {
            return false;
        }

        for (size_t i = 0; i < size; ++i)
        {
            if (isZeroReading(lut[i]))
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
            lut[i].x1 = smoothChannel(prevOriginal.x1, currOriginal.x1, nextOriginal.x1);
            lut[i].z1 = smoothChannel(prevOriginal.z1, currOriginal.z1, nextOriginal.z1);
            lut[i].x2 = smoothChannel(prevOriginal.x2, currOriginal.x2, nextOriginal.x2);
            lut[i].z2 = smoothChannel(prevOriginal.z2, currOriginal.z2, nextOriginal.z2);
            prevOriginal = currOriginal;
        }

        if (isZeroReading(lut[0]) || isZeroReading(lut[size - 1]))
        {
            return false;
        }
        return true;
    }

    std::optional<float> interpolateLUTPosition(const PosSensorReading *lut, size_t size,
                                                const PosSensorReading &sample)
    {
        if (lut == nullptr || size < 2)
        {
            return std::nullopt;
        }

        const FeatureVector sampleFeat = toFeatureVector(sample);

        size_t nearestIndex = size;
        float nearestDistSq = std::numeric_limits<float>::max();
        for (size_t i = 0; i < size; ++i)
        {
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

        if (nearestIndex > 0)
        {
            const SegmentProjection left =
                projectOntoSegment(toFeatureVector(lut[nearestIndex - 1]), nearestFeat, sampleFeat);
            bestDistSq = left.distSq;
            bestPos = static_cast<float>(nearestIndex - 1) + left.t;
        }

        if (nearestIndex + 1 < size)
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
}
