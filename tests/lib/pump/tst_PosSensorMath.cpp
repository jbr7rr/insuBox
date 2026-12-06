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

TEST(PosSensorMathTest, InterpolateLUTProjectsUnbiasedWithPerpendicularNoise)
{
    // Straight line along x2 with step +100 per unit
    const std::array<PosSensorReading, 5> lut = {{
        {20000, 20000, 18000, 16000},
        {20000, 20000, 18100, 16000},
        {20000, 20000, 18200, 16000},
        {20000, 20000, 18300, 16000},
        {20000, 20000, 18400, 16000},
    }};

    // Exact 2.25 with large perpendicular noise (+300 on z2) must still project to 2.25
    const PosSensorReading sample225 = {20000, 20000, 18225, 16300};
    const auto pos225 = interpolateLUTPosition(lut.data(), lut.size(), sample225);
    ASSERT_TRUE(pos225.has_value());
    EXPECT_NEAR(*pos225, 2.25f, 1e-4f);

    // Exact 2.00 with large perpendicular noise must stay at 2.00 (no midpoint pull)
    const PosSensorReading sample200 = {20000, 20000, 18200, 16500};
    const auto pos200 = interpolateLUTPosition(lut.data(), lut.size(), sample200);
    ASSERT_TRUE(pos200.has_value());
    EXPECT_NEAR(*pos200, 2.00f, 1e-4f);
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
