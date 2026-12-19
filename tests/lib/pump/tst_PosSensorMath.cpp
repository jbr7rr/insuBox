#include <gtest/gtest.h>
#include <pump/insubox/posSensor/PosSensorMath.h>

#include <array>
#include <cmath>

using namespace PosSensorMath;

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

TEST(PosSensorMathTest, SensorDistanceComputesFourDimensionalEuclideanNorm)
{
    const PosSensorReading a = {20000, 20000, 20000, 20000};
    const PosSensorReading b = {20003, 20004, 20000, 20000};
    const PosSensorReading c = {20010, 20010, 20010, 20010};

    EXPECT_FLOAT_EQ(sensorDistance(a, a), 0.0f);
    EXPECT_FLOAT_EQ(sensorDistance(a, b), 5.0f);
    EXPECT_FLOAT_EQ(sensorDistance(a, c), 20.0f);
}

TEST(PosSensorMathTest, SmoothLUTRejectsInvalidInputsAndZeroEntries)
{
    std::array<PosSensorReading, 3> lut = {{
        {20000, 20000, 18000, 16000},
        {0, 0, 0, 0},
        {20000, 20000, 17800, 16200},
    }};

    EXPECT_FALSE(smoothLUT(nullptr, 3));
    EXPECT_FALSE(smoothLUT(lut.data(), 1));
    EXPECT_FALSE(smoothLUT(lut.data(), lut.size()));
}

TEST(PosSensorMathTest, SmoothLUTKeepsEndpointsUnshiftedAndSmoothsInterior)
{
    std::array<PosSensorReading, 4> lut = {{
        {10000, 20000, 18000, 16000},
        {10100, 20000, 18100, 16000},
        {10200, 20000, 18400, 16000},
        {10300, 20000, 18300, 16000},
    }};

    ASSERT_TRUE(smoothLUT(lut.data(), lut.size()));

    // Endpoints stay unshifted
    EXPECT_EQ(lut[0].x1, 10000);
    EXPECT_EQ(lut[0].x2, 18000);
    EXPECT_EQ(lut[3].x1, 10300);
    EXPECT_EQ(lut[3].x2, 18300);

    // Interior uses symmetric [0.3, 0.4, 0.3] over original neighbors
    // lut[1].x2 = 0.3*18000 + 0.4*18100 + 0.3*18400 = 18160
    EXPECT_EQ(lut[1].x2, 18160);
    // lut[2].x2 = 0.3*18100 + 0.4*18400 + 0.3*18300 = 18280
    EXPECT_EQ(lut[2].x2, 18280);
}

TEST(PosSensorMathTest, InterpolateLUTRejectsInvalidInputs)
{
    std::array<PosSensorReading, 2> lut = {{
        {20000, 20000, 18000, 16000},
        {20000, 20000, 17900, 16100},
    }};
    EXPECT_FALSE(interpolateLUTPosition(nullptr, 2, lut[0]).has_value());
    EXPECT_FALSE(interpolateLUTPosition(lut.data(), 1, lut[0]).has_value());
}

TEST(PosSensorMathTest, InterpolateLUTClampsBehindStartAndPastEnd)
{
    // Modeled directly on Run #5 bottom sensor curve near pos 0..3
    const std::array<PosSensorReading, 4> lut = {{
        {19940, 20020, 18680, 16100},
        {19940, 20020, 18550, 16150},
        {19950, 20020, 18410, 16250},
        {19940, 20020, 18270, 16400},
    }};

    // Sample behind LUT[0] (reproduces the real hardware -419 G vs -390 G case)
    const PosSensorReading behindZero = {19950, 20020, 19090, 15810};
    const auto posBehind = interpolateLUTPosition(lut.data(), lut.size(), behindZero);
    ASSERT_TRUE(posBehind.has_value());
    EXPECT_FLOAT_EQ(*posBehind, 0.0f);

    // Sample past LUT[3]
    const PosSensorReading pastEnd = {19940, 20020, 17900, 16900};
    const auto posPast = interpolateLUTPosition(lut.data(), lut.size(), pastEnd);
    ASSERT_TRUE(posPast.has_value());
    EXPECT_FLOAT_EQ(*posPast, 3.0f);
}

TEST(PosSensorMathTest, InterpolateLUTRejectsNoiseOnInactiveSensor)
{
    // Straight line along x2 with step +100 per unit (sensor 1 constant at zero field)
    const std::array<PosSensorReading, 5> lut = {{
        {20000, 20000, 18000, 16000},
        {20000, 20000, 18100, 16000},
        {20000, 20000, 18200, 16000},
        {20000, 20000, 18300, 16000},
        {20000, 20000, 18400, 16000},
    }};

    // Perpendicular noise on the inactive sensor (+300/+500 on x1/z1) must not pull position
    const PosSensorReading sample225 = {20300, 20500, 18225, 16000};
    const auto pos225 = interpolateLUTPosition(lut.data(), lut.size(), sample225);
    ASSERT_TRUE(pos225.has_value());
    EXPECT_NEAR(*pos225, 2.25f, 0.01f);

    // Exact 2.00 with large perpendicular noise on the inactive sensor must stay at 2.00
    const PosSensorReading sample200 = {20300, 20500, 18200, 16000};
    const auto pos200 = interpolateLUTPosition(lut.data(), lut.size(), sample200);
    ASSERT_TRUE(pos200.has_value());
    EXPECT_NEAR(*pos200, 2.00f, 1e-4f);
}

TEST(PosSensorMathTest, InterpolateLUTActiveSensorAngleShiftIsKnownTradeoff)
{
    // Straight line along x2 with constant z2 (-400 G): raw-perpendicular noise on z2 rotates
    // the active sensor's 2D vector angle, so soft-normalization (R0 = 100 G) intentionally
    // maps it to a shifted position instead of projecting it away. Pinning these values makes
    // any future R0 trade-off change explicit.
    const std::array<PosSensorReading, 5> lut = {{
        {20000, 20000, 18000, 16000},
        {20000, 20000, 18100, 16000},
        {20000, 20000, 18200, 16000},
        {20000, 20000, 18300, 16000},
        {20000, 20000, 18400, 16000},
    }};

    const PosSensorReading sample225 = {20000, 20000, 18225, 16300};
    const auto pos225 = interpolateLUTPosition(lut.data(), lut.size(), sample225);
    ASSERT_TRUE(pos225.has_value());
    EXPECT_NEAR(*pos225, 0.87f, 0.02f);

    const PosSensorReading sample200 = {20000, 20000, 18200, 16500};
    const auto pos200 = interpolateLUTPosition(lut.data(), lut.size(), sample200);
    ASSERT_TRUE(pos200.has_value());
    EXPECT_NEAR(*pos200, 0.00f, 0.02f);
}

TEST(PosSensorMathTest, InterpolateLUTIsRobustToRadialMagnitudeScaling)
{
    // Modeled directly on PETG hardware LUT around 246..252 U (top sensor near ~500 G lobe)
    const std::array<PosSensorReading, 7> lut = {{
        {20365, 14655, 19921, 19946},
        {20562, 14765, 19925, 19946},
        {20747, 14993, 19925, 19945},
        {20918, 15141, 19925, 19946},
        {21083, 15289, 19924, 19946},
        {21228, 15439, 19926, 19943},
        {21338, 15603, 19926, 19945},
    }};

    const auto scaleReading = [](const PosSensorReading &base, float scaleTop, float scaleBot) -> PosSensorReading {
        constexpr float ZERO = GAUSS_OFFSET * GAUSS_SCALE;
        const auto apply = [ZERO](uint16_t v, float s) -> uint16_t {
            return static_cast<uint16_t>(std::lround(ZERO + (static_cast<float>(v) - ZERO) * s));
        };
        return {
            apply(base.x1, scaleTop),
            apply(base.z1, scaleTop),
            apply(base.x2, scaleBot),
            apply(base.z2, scaleBot),
        };
    };

    // Index 4 corresponds to 250 U; simulate +/-15% radial standoff shift on the top sensor
    const PosSensorReading closerSample = scaleReading(lut[4], 1.15f, 1.0f);
    const auto posCloser = interpolateLUTPosition(lut.data(), lut.size(), closerSample);
    ASSERT_TRUE(posCloser.has_value());
    EXPECT_NEAR(*posCloser, 4.0f, 0.45f);

    const PosSensorReading fartherSample = scaleReading(lut[4], 0.85f, 1.0f);
    const auto posFarther = interpolateLUTPosition(lut.data(), lut.size(), fartherSample);
    ASSERT_TRUE(posFarther.has_value());
    EXPECT_NEAR(*posFarther, 4.0f, 0.45f);

    // Simulate uniform -6% magnet weakening (+50 C thermal shift) across both sensors
    const PosSensorReading warmSample = scaleReading(lut[3], 0.94f, 0.94f);
    const auto posWarm = interpolateLUTPosition(lut.data(), lut.size(), warmSample);
    ASSERT_TRUE(posWarm.has_value());
    EXPECT_NEAR(*posWarm, 3.0f, 0.25f);
}

TEST(PosSensorMathTest, InterpolateLUTIsMonotonicAlongHardwareArc)
{
    const std::array<PosSensorReading, 7> lut = {{
        {20365, 14655, 19921, 19946},
        {20562, 14765, 19925, 19946},
        {20747, 14993, 19925, 19945},
        {20918, 15141, 19925, 19946},
        {21083, 15289, 19924, 19946},
        {21228, 15439, 19926, 19943},
        {21338, 15603, 19926, 19945},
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
            const PosSensorReading mid = {
                static_cast<uint16_t>((lut[i].x1 + lut[i + 1].x1) / 2),
                static_cast<uint16_t>((lut[i].z1 + lut[i + 1].z1) / 2),
                static_cast<uint16_t>((lut[i].x2 + lut[i + 1].x2) / 2),
                static_cast<uint16_t>((lut[i].z2 + lut[i + 1].z2) / 2),
            };
            const auto midPos = interpolateLUTPosition(lut.data(), lut.size(), mid);
            ASSERT_TRUE(midPos.has_value());
            EXPECT_GT(*midPos, static_cast<float>(i) + 0.25f);
            EXPECT_LT(*midPos, static_cast<float>(i) + 0.75f);
        }
    }
}

TEST(PosSensorMathTest, InterpolateLUTHandlesFlatDuplicateSegmentSafely)
{
    const std::array<PosSensorReading, 3> lut = {{
        {20000, 20000, 18000, 16000},
        {20000, 20000, 18000, 16000},
        {20000, 20000, 18200, 16000},
    }};

    const PosSensorReading sample = {20000, 20000, 18000, 16000};
    const auto pos = interpolateLUTPosition(lut.data(), lut.size(), sample);
    ASSERT_TRUE(pos.has_value());
    EXPECT_FALSE(std::isnan(*pos));
    EXPECT_GE(*pos, 0.0f);
    EXPECT_LE(*pos, 2.0f);
}
