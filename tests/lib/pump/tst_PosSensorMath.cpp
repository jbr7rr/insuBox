#include <gtest/gtest.h>
#include <pump/insubox/posSensor/PosSensorMath.h>
#include <zephyr/settings/settings.h>

#include <array>
#include <cmath>
#include <cstring>
#include <vector>

using namespace PosSensorMath;

namespace
{
    constexpr PosSensorReading r2(uint16_t x1, uint16_t z1, uint16_t x2, uint16_t z2)
    {
        return PosSensorReading::fromTwoSensors(x1, z1, x2, z2);
    }

    constexpr PosSensorReading r3(uint16_t x1, uint16_t z1, uint16_t x2, uint16_t z2, uint16_t x3, uint16_t z3)
    {
        return PosSensorReading::fromThreeSensors(x1, z1, x2, z2, x3, z3);
    }
} // namespace

TEST(PosSensorMathTest, IsValidReadingValidatesCountAndChannelBounds)
{
    EXPECT_TRUE(isValidReading(r2(20000, 20000, 18000, 16000)));
    EXPECT_TRUE(isValidReading(r3(20000, 20000, 19000, 18000, 17000, 16000)));

    PosSensorReading badCountZero = r2(20000, 20000, 20000, 20000);
    badCountZero.sensorCount = 0;
    EXPECT_FALSE(isValidReading(badCountZero));

    PosSensorReading badCountFour = r3(20000, 20000, 20000, 20000, 20000, 20000);
    badCountFour.sensorCount = 4;
    EXPECT_FALSE(isValidReading(badCountFour));

    EXPECT_FALSE(isValidReading(r2(SCALED_MAX + 1, 20000, 20000, 20000)));
    EXPECT_FALSE(isValidReading(r3(20000, 20000, 20000, 20000, 20000, SCALED_MAX + 1)));
}

TEST(PosSensorMathTest, TransformGaussToScaledPreservesFractionalResolution)
{
    EXPECT_EQ(transformGaussToScaled(0, 0), 20000);
    EXPECT_EQ(transformGaussToScaled(12, 340000), 20123);
    EXPECT_EQ(transformGaussToScaled(12, 360000), 20124);
    EXPECT_EQ(transformGaussToScaled(-138, -208007), 18618);
    EXPECT_EQ(transformGaussToScaled(-389, -355468), 16106);
}

TEST(PosSensorMathTest, TransformGaussToScaledClampsToValidRange)
{
    EXPECT_EQ(transformGaussToScaled(-2000, 0), 0);
    EXPECT_EQ(transformGaussToScaled(-2500, 0), 0);
    EXPECT_EQ(transformGaussToScaled(2000, 0), 40000);
    EXPECT_EQ(transformGaussToScaled(2500, 500000), 40000);
}

TEST(PosSensorMathTest, SensorDistanceComputesFourAndSixDimensionalEuclideanNorm)
{
    const PosSensorReading a = r2(20000, 20000, 20000, 20000);
    const PosSensorReading b = r2(20003, 20004, 20000, 20000);
    const PosSensorReading c = r2(20010, 20010, 20010, 20010);

    const auto dAA = sensorDistance(a, a);
    const auto dAB = sensorDistance(a, b);
    const auto dAC = sensorDistance(a, c);
    ASSERT_TRUE(dAA.has_value());
    ASSERT_TRUE(dAB.has_value());
    ASSERT_TRUE(dAC.has_value());
    EXPECT_FLOAT_EQ(*dAA, 0.0f);
    EXPECT_FLOAT_EQ(*dAB, 5.0f);
    EXPECT_FLOAT_EQ(*dAC, 20.0f);

    // 3-sensor (6D) Euclidean norm: sqrt(3^2 + 4^2 + 0 + 0 + 12^2 + 0) = 13
    const PosSensorReading a3 = r3(20000, 20000, 20000, 20000, 20000, 20000);
    const PosSensorReading b3 = r3(20003, 20004, 20000, 20000, 20012, 20000);
    const auto d3 = sensorDistance(a3, b3);
    ASSERT_TRUE(d3.has_value());
    EXPECT_FLOAT_EQ(*d3, 13.0f);

    // Mismatched sensor count returns nullopt safely (never 0)
    EXPECT_FALSE(sensorDistance(a, a3).has_value());
    EXPECT_FALSE(sensorDistanceSquared(a, a3).has_value());
}

TEST(PosSensorMathTest, SmoothLUTRejectsInvalidInputsZeroEntriesAndMismatchedCounts)
{
    std::array<PosSensorReading, 3> lut = {{
        r2(20000, 20000, 18000, 16000),
        r2(0, 0, 0, 0),
        r2(20000, 20000, 17800, 16200),
    }};

    EXPECT_FALSE(smoothLUT(nullptr, 3));
    EXPECT_FALSE(smoothLUT(lut.data(), 1));
    EXPECT_FALSE(smoothLUT(lut.data(), lut.size()));

    std::array<PosSensorReading, 2> mixedLut = {{
        r2(20000, 20000, 18000, 16000),
        r3(20000, 20000, 19000, 19000, 17800, 16200),
    }};
    EXPECT_FALSE(smoothLUT(mixedLut.data(), mixedLut.size()));
}

TEST(PosSensorMathTest, SmoothLUTKeepsEndpointsUnshiftedAndSmoothsInteriorTwoAndThreeSensors)
{
    std::array<PosSensorReading, 4> lut = {{
        r2(10000, 20000, 18000, 16000),
        r2(10100, 20000, 18100, 16000),
        r2(10200, 20000, 18400, 16000),
        r2(10300, 20000, 18300, 16000),
    }};

    ASSERT_TRUE(smoothLUT(lut.data(), lut.size()));

    // Endpoints stay unshifted
    EXPECT_EQ(lut[0].sensors[0].x, 10000);
    EXPECT_EQ(lut[0].sensors[1].x, 18000);
    EXPECT_EQ(lut[3].sensors[0].x, 10300);
    EXPECT_EQ(lut[3].sensors[1].x, 18300);

    // Interior uses symmetric [0.3, 0.4, 0.3] over original neighbors
    EXPECT_EQ(lut[1].sensors[1].x, 18160);
    EXPECT_EQ(lut[2].sensors[1].x, 18280);

    // 3-sensor LUT smoothing
    std::array<PosSensorReading, 4> lut3 = {{
        r3(10000, 20000, 15000, 20000, 18000, 16000),
        r3(10100, 20000, 15200, 20000, 18100, 16000),
        r3(10200, 20000, 15500, 20000, 18400, 16000),
        r3(10300, 20000, 15600, 20000, 18300, 16000),
    }};
    ASSERT_TRUE(smoothLUT(lut3.data(), lut3.size()));
    EXPECT_EQ(lut3[0].sensors[2].x, 18000);
    EXPECT_EQ(lut3[3].sensors[2].x, 18300);
    EXPECT_EQ(lut3[1].sensors[1].x, 15230); // 0.3*15000 + 0.4*15200 + 0.3*15500
    EXPECT_EQ(lut3[1].sensors[2].x, 18160);
}

TEST(PosSensorMathTest, InterpolateLUTRejectsInvalidInputsAndMismatchedCounts)
{
    std::array<PosSensorReading, 2> lut = {{
        r2(20000, 20000, 18000, 16000),
        r2(20000, 20000, 17900, 16100),
    }};
    EXPECT_FALSE(interpolateLUTPosition(nullptr, 2, lut[0]).has_value());
    EXPECT_FALSE(interpolateLUTPosition(lut.data(), 1, lut[0]).has_value());
    EXPECT_FALSE(interpolateLUTPosition(lut.data(), 2, r3(20000, 20000, 20000, 20000, 18000, 16000)).has_value());
    EXPECT_FALSE(interpolateLUTPosition(lut.data(), 2, r2(SCALED_MAX + 1, 20000, 18000, 16000)).has_value());
}

TEST(PosSensorMathTest, InterpolateLUTClampsBehindStartAndPastEnd)
{
    // Modeled directly on Run #5 bottom sensor curve near pos 0..3
    const std::array<PosSensorReading, 4> lut = {{
        r2(19940, 20020, 18680, 16100),
        r2(19940, 20020, 18550, 16150),
        r2(19950, 20020, 18410, 16250),
        r2(19940, 20020, 18270, 16400),
    }};

    const PosSensorReading behindZero = r2(19950, 20020, 19090, 15810);
    const auto posBehind = interpolateLUTPosition(lut.data(), lut.size(), behindZero);
    ASSERT_TRUE(posBehind.has_value());
    EXPECT_FLOAT_EQ(*posBehind, 0.0f);

    const PosSensorReading pastEnd = r2(19940, 20020, 17900, 16900);
    const auto posPast = interpolateLUTPosition(lut.data(), lut.size(), pastEnd);
    ASSERT_TRUE(posPast.has_value());
    EXPECT_FLOAT_EQ(*posPast, 3.0f);
}

TEST(PosSensorMathTest, InterpolateLUTRejectsNoiseOnInactiveSensor)
{
    const std::array<PosSensorReading, 5> lut = {{
        r2(20000, 20000, 18000, 16000),
        r2(20000, 20000, 18100, 16000),
        r2(20000, 20000, 18200, 16000),
        r2(20000, 20000, 18300, 16000),
        r2(20000, 20000, 18400, 16000),
    }};

    const PosSensorReading sample225 = r2(20300, 20500, 18225, 16000);
    const auto pos225 = interpolateLUTPosition(lut.data(), lut.size(), sample225);
    ASSERT_TRUE(pos225.has_value());
    EXPECT_NEAR(*pos225, 2.25f, 0.01f);

    const PosSensorReading sample200 = r2(20300, 20500, 18200, 16000);
    const auto pos200 = interpolateLUTPosition(lut.data(), lut.size(), sample200);
    ASSERT_TRUE(pos200.has_value());
    EXPECT_NEAR(*pos200, 2.00f, 1e-4f);
}

TEST(PosSensorMathTest, InterpolateLUTActiveSensorAngleShiftIsKnownTradeoff)
{
    const std::array<PosSensorReading, 5> lut = {{
        r2(20000, 20000, 18000, 16000),
        r2(20000, 20000, 18100, 16000),
        r2(20000, 20000, 18200, 16000),
        r2(20000, 20000, 18300, 16000),
        r2(20000, 20000, 18400, 16000),
    }};

    const PosSensorReading sample225 = r2(20000, 20000, 18225, 16300);
    const auto pos225 = interpolateLUTPosition(lut.data(), lut.size(), sample225);
    ASSERT_TRUE(pos225.has_value());
    EXPECT_NEAR(*pos225, 0.87f, 0.02f);

    const PosSensorReading sample200 = r2(20000, 20000, 18200, 16500);
    const auto pos200 = interpolateLUTPosition(lut.data(), lut.size(), sample200);
    ASSERT_TRUE(pos200.has_value());
    EXPECT_NEAR(*pos200, 0.00f, 0.02f);
}

TEST(PosSensorMathTest, InterpolateLUTIsRobustToRadialMagnitudeScaling)
{
    const std::array<PosSensorReading, 7> lut = {{
        r2(20365, 14655, 19921, 19946),
        r2(20562, 14765, 19925, 19946),
        r2(20747, 14993, 19925, 19945),
        r2(20918, 15141, 19925, 19946),
        r2(21083, 15289, 19924, 19946),
        r2(21228, 15439, 19926, 19943),
        r2(21338, 15603, 19926, 19945),
    }};

    const auto scaleReading = [](const PosSensorReading &base, float scaleTop, float scaleBot) -> PosSensorReading {
        constexpr float ZERO = GAUSS_OFFSET * GAUSS_SCALE;
        const auto apply = [ZERO](uint16_t v, float s) -> uint16_t {
            return static_cast<uint16_t>(std::lround(ZERO + (static_cast<float>(v) - ZERO) * s));
        };
        return r2(apply(base.sensors[0].x, scaleTop), apply(base.sensors[0].z, scaleTop),
                  apply(base.sensors[1].x, scaleBot), apply(base.sensors[1].z, scaleBot));
    };

    const PosSensorReading closerSample = scaleReading(lut[4], 1.15f, 1.0f);
    const auto posCloser = interpolateLUTPosition(lut.data(), lut.size(), closerSample);
    ASSERT_TRUE(posCloser.has_value());
    EXPECT_NEAR(*posCloser, 4.0f, 0.45f);

    const PosSensorReading fartherSample = scaleReading(lut[4], 0.85f, 1.0f);
    const auto posFarther = interpolateLUTPosition(lut.data(), lut.size(), fartherSample);
    ASSERT_TRUE(posFarther.has_value());
    EXPECT_NEAR(*posFarther, 4.0f, 0.45f);

    const PosSensorReading warmSample = scaleReading(lut[3], 0.94f, 0.94f);
    const auto posWarm = interpolateLUTPosition(lut.data(), lut.size(), warmSample);
    ASSERT_TRUE(posWarm.has_value());
    EXPECT_NEAR(*posWarm, 3.0f, 0.25f);
}

TEST(PosSensorMathTest, InterpolateLUTIsMonotonicAlongHardwareArc)
{
    const std::array<PosSensorReading, 7> lut = {{
        r2(20365, 14655, 19921, 19946),
        r2(20562, 14765, 19925, 19946),
        r2(20747, 14993, 19925, 19945),
        r2(20918, 15141, 19925, 19946),
        r2(21083, 15289, 19924, 19946),
        r2(21228, 15439, 19926, 19943),
        r2(21338, 15603, 19926, 19945),
    }};

    float prevPos = -1.0f;
    for (size_t i = 0; i < lut.size(); ++i)
    {
        const auto pos = interpolateLUTPosition(lut.data(), lut.size(), lut[i]);
        ASSERT_TRUE(pos.has_value());
        EXPECT_NEAR(*pos, static_cast<float>(i), 1e-4f);
        EXPECT_GT(*pos, prevPos);
        prevPos = *pos;

        if (i + 1 < lut.size())
        {
            const PosSensorReading mid = r2(static_cast<uint16_t>((lut[i].sensors[0].x + lut[i + 1].sensors[0].x) / 2),
                                            static_cast<uint16_t>((lut[i].sensors[0].z + lut[i + 1].sensors[0].z) / 2),
                                            static_cast<uint16_t>((lut[i].sensors[1].x + lut[i + 1].sensors[1].x) / 2),
                                            static_cast<uint16_t>((lut[i].sensors[1].z + lut[i + 1].sensors[1].z) / 2));
            const auto midPos = interpolateLUTPosition(lut.data(), lut.size(), mid);
            ASSERT_TRUE(midPos.has_value());
            EXPECT_GT(*midPos, static_cast<float>(i) + 0.25f);
            EXPECT_LT(*midPos, static_cast<float>(i) + 0.75f);
        }
    }
}

TEST(PosSensorMathTest, InterpolateLUTSupportsThreeCollinearSensors)
{
    // Three-sensor arc (top, middle, bottom) simulating v0.3 handoff across middle sensor
    const std::array<PosSensorReading, 5> lut = {{
        r3(20010, 20010, 20400, 17000, 18500, 16000),
        r3(20050, 19900, 20800, 16200, 19200, 17500),
        r3(20150, 19500, 21200, 15600, 19700, 19000),
        r3(20400, 18500, 21600, 16200, 19900, 19700),
        r3(20900, 17200, 21900, 17200, 19980, 19950),
    }};

    for (size_t i = 0; i < lut.size(); ++i)
    {
        const auto pos = interpolateLUTPosition(lut.data(), lut.size(), lut[i]);
        ASSERT_TRUE(pos.has_value());
        EXPECT_NEAR(*pos, static_cast<float>(i), 1e-4f);
    }

    // Midpoint between index 1 and 2
    const PosSensorReading mid = r3(20100, 19700, 21000, 15900, 19450, 18250);
    const auto midPos = interpolateLUTPosition(lut.data(), lut.size(), mid);
    ASSERT_TRUE(midPos.has_value());
    EXPECT_GT(*midPos, 1.25f);
    EXPECT_LT(*midPos, 1.75f);
}

TEST(PosSensorMathTest, InterpolateLUTHandlesFlatDuplicateSegmentSafely)
{
    const std::array<PosSensorReading, 3> lut = {{
        r2(20000, 20000, 18000, 16000),
        r2(20000, 20000, 18000, 16000),
        r2(20000, 20000, 18200, 16000),
    }};

    const PosSensorReading sample = r2(20000, 20000, 18000, 16000);
    const auto pos = interpolateLUTPosition(lut.data(), lut.size(), sample);
    ASSERT_TRUE(pos.has_value());
    EXPECT_FALSE(std::isnan(*pos));
    EXPECT_GE(*pos, 0.0f);
    EXPECT_LE(*pos, 2.0f);
}

TEST(PosSensorMathTest, CompactPackedLUTFitsInSingleNvsSectorAndRoundTrips)
{
    constexpr size_t FULL_LUT_ENTRIES = 301U;
    static_assert(packedLutByteSize(FULL_LUT_ENTRIES, 2U) == 2409U, "2-sensor compact LUT size mismatch");
    static_assert(packedLutByteSize(FULL_LUT_ENTRIES, 3U) == 3613U, "3-sensor compact LUT size mismatch");

    settings_subsys_init();

    // Verify 3-sensor 301-entry LUT packs, saves to NVS (<= 4096 B sector), and unpacks identically
    std::vector<PosSensorReading> lut3(FULL_LUT_ENTRIES);
    for (size_t i = 0; i < FULL_LUT_ENTRIES; ++i)
    {
        lut3[i] =
            r3(static_cast<uint16_t>(18000U + i), static_cast<uint16_t>(19000U + i), static_cast<uint16_t>(20000U + i),
               static_cast<uint16_t>(21000U + i), static_cast<uint16_t>(22000U + i), static_cast<uint16_t>(23000U + i));
    }

    std::vector<uint8_t> packed(packedLutByteSize(FULL_LUT_ENTRIES, 3U), 0U);
    ASSERT_TRUE(packLUT(lut3.data(), lut3.size(), 3U, packed.data(), packed.size()));
    ASSERT_EQ(settings_save_one("ibs/posLUT_test", packed.data(), packed.size()), 0);

    std::vector<PosSensorReading> unpacked(FULL_LUT_ENTRIES);
    ASSERT_TRUE(unpackLUT(packed.data(), packed.size(), 3U, unpacked.data(), unpacked.size()));
    EXPECT_EQ(unpacked[0].sensorCount, 3U);
    EXPECT_EQ(unpacked[300].sensors[2].z, 23300U);

    // Reject mismatched expected sensor count
    EXPECT_FALSE(unpackLUT(packed.data(), packed.size(), 2U, unpacked.data(), unpacked.size()));

    // Reject corrupted mid-LUT entry (out-of-range channel > SCALED_MAX)
    std::vector<uint8_t> corrupted = packed;
    const uint16_t badVal = SCALED_MAX + 5U;
    std::memcpy(corrupted.data() + 1U + (150U * 3U * sizeof(MagAxisPair)), &badVal, sizeof(badVal));
    EXPECT_FALSE(unpackLUT(corrupted.data(), corrupted.size(), 3U, unpacked.data(), unpacked.size()));

    (void)settings_delete("ibs/posLUT_test");
}
