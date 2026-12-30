#include <gtest/gtest.h>
#include <pump/insubox/posSensor/PosSensorMath.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/crc.h>

#include <algorithm>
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
    // Arrange
    const PosSensorReading validTwo = r2(20000, 20000, 18000, 16000);
    const PosSensorReading validThree = r3(20000, 20000, 19000, 18000, 17000, 16000);

    PosSensorReading badCountZero = r2(20000, 20000, 20000, 20000);
    badCountZero.sensorCount = 0;

    PosSensorReading badCountFour = r3(20000, 20000, 20000, 20000, 20000, 20000);
    badCountFour.sensorCount = 4;

    const PosSensorReading badChannelTwo = r2(SCALED_MAX + 1, 20000, 20000, 20000);
    const PosSensorReading badChannelThree = r3(20000, 20000, 20000, 20000, 20000, SCALED_MAX + 1);

    // Act
    const bool validTwoRes = isValidReading(validTwo);
    const bool validThreeRes = isValidReading(validThree);
    const bool badCountZeroRes = isValidReading(badCountZero);
    const bool badCountFourRes = isValidReading(badCountFour);
    const bool badChannelTwoRes = isValidReading(badChannelTwo);
    const bool badChannelThreeRes = isValidReading(badChannelThree);

    // Assert
    EXPECT_TRUE(validTwoRes);
    EXPECT_TRUE(validThreeRes);
    EXPECT_FALSE(badCountZeroRes);
    EXPECT_FALSE(badCountFourRes);
    EXPECT_FALSE(badChannelTwoRes);
    EXPECT_FALSE(badChannelThreeRes);
}

TEST(PosSensorMathTest, TransformGaussToScaledPreservesFractionalResolution)
{
    // Arrange
    constexpr int32_t zeroVal1 = 0;
    constexpr int32_t zeroVal2 = 0;

    // Act
    const uint16_t zero = transformGaussToScaled(zeroVal1, zeroVal2);
    const uint16_t posDown = transformGaussToScaled(12, 340000);
    const uint16_t posUp = transformGaussToScaled(12, 360000);
    const uint16_t neg1 = transformGaussToScaled(-138, -208007);
    const uint16_t neg2 = transformGaussToScaled(-389, -355468);

    // Assert
    EXPECT_EQ(zero, 20000);
    EXPECT_EQ(posDown, 20123);
    EXPECT_EQ(posUp, 20124);
    EXPECT_EQ(neg1, 18618);
    EXPECT_EQ(neg2, 16106);
}

TEST(PosSensorMathTest, TransformGaussToScaledClampsToValidRange)
{
    // Arrange
    constexpr int32_t minBoundGauss = -2000;
    constexpr int32_t maxBoundGauss = 2000;

    // Act
    const uint16_t minExact = transformGaussToScaled(minBoundGauss, 0);
    const uint16_t minUnder = transformGaussToScaled(-2500, 0);
    const uint16_t maxExact = transformGaussToScaled(maxBoundGauss, 0);
    const uint16_t maxOver = transformGaussToScaled(2500, 500000);

    // Assert
    EXPECT_EQ(minExact, 0);
    EXPECT_EQ(minUnder, 0);
    EXPECT_EQ(maxExact, 40000);
    EXPECT_EQ(maxOver, 40000);
}

TEST(PosSensorMathTest, SensorDistanceComputesFourAndSixDimensionalEuclideanNorm)
{
    // Arrange
    const PosSensorReading a = r2(20000, 20000, 20000, 20000);
    const PosSensorReading b = r2(20003, 20004, 20000, 20000);
    const PosSensorReading c = r2(20010, 20010, 20010, 20010);

    // Act
    const auto dAA = sensorDistance(a, a);
    const auto dAB = sensorDistance(a, b);
    const auto dAC = sensorDistance(a, c);

    // Assert
    ASSERT_TRUE(dAA.has_value());
    ASSERT_TRUE(dAB.has_value());
    ASSERT_TRUE(dAC.has_value());
    EXPECT_FLOAT_EQ(*dAA, 0.0f);
    EXPECT_FLOAT_EQ(*dAB, 5.0f);
    EXPECT_FLOAT_EQ(*dAC, 20.0f);

    // Arrange - 3-sensor (6D) Euclidean norm: sqrt(3^2 + 4^2 + 0 + 0 + 12^2 + 0) = 13
    const PosSensorReading a3 = r3(20000, 20000, 20000, 20000, 20000, 20000);
    const PosSensorReading b3 = r3(20003, 20004, 20000, 20000, 20012, 20000);

    // Act
    const auto d3 = sensorDistance(a3, b3);
    const auto mismatchDist = sensorDistance(a, a3);
    const auto mismatchDistSq = sensorDistanceSquared(a, a3);

    // Assert
    ASSERT_TRUE(d3.has_value());
    EXPECT_FLOAT_EQ(*d3, 13.0f);

    // Mismatched sensor count returns nullopt safely (never 0)
    EXPECT_FALSE(mismatchDist.has_value());
    EXPECT_FALSE(mismatchDistSq.has_value());
}

TEST(PosSensorMathTest, SmoothLUTRejectsInvalidInputsZeroEntriesAndMismatchedCounts)
{
    // Arrange
    std::array<PosSensorReading, 3> lut = {{
        r2(20000, 20000, 18000, 16000),
        r2(0, 0, 0, 0),
        r2(20000, 20000, 17800, 16200),
    }};
    std::array<PosSensorReading, 2> mixedLut = {{
        r2(20000, 20000, 18000, 16000),
        r3(20000, 20000, 19000, 19000, 17800, 16200),
    }};

    // Act
    const bool nullRes = smoothLUT(nullptr, 3);
    const bool tooShortRes = smoothLUT(lut.data(), 1);
    const bool zeroEntryRes = smoothLUT(lut.data(), lut.size());
    const bool mixedRes = smoothLUT(mixedLut.data(), mixedLut.size());

    // Assert
    EXPECT_FALSE(nullRes);
    EXPECT_FALSE(tooShortRes);
    EXPECT_FALSE(zeroEntryRes);
    EXPECT_FALSE(mixedRes);
}

TEST(PosSensorMathTest, SmoothLUTKeepsEndpointsUnshiftedAndSmoothsInteriorTwoAndThreeSensors)
{
    // Arrange
    std::array<PosSensorReading, 4> lut = {{
        r2(10000, 20000, 18000, 16000),
        r2(10100, 20000, 18100, 16000),
        r2(10200, 20000, 18400, 16000),
        r2(10300, 20000, 18300, 16000),
    }};

    // Act
    const bool ok2 = smoothLUT(lut.data(), lut.size());

    // Assert
    ASSERT_TRUE(ok2);

    // Endpoints stay unshifted
    EXPECT_EQ(lut[0].sensors[0].x, 10000);
    EXPECT_EQ(lut[0].sensors[1].x, 18000);
    EXPECT_EQ(lut[3].sensors[0].x, 10300);
    EXPECT_EQ(lut[3].sensors[1].x, 18300);

    // Interior uses symmetric [0.3, 0.4, 0.3] over original neighbors
    EXPECT_EQ(lut[1].sensors[1].x, 18160);
    EXPECT_EQ(lut[2].sensors[1].x, 18280);

    // Arrange - 3-sensor LUT smoothing
    std::array<PosSensorReading, 4> lut3 = {{
        r3(10000, 20000, 15000, 20000, 18000, 16000),
        r3(10100, 20000, 15200, 20000, 18100, 16000),
        r3(10200, 20000, 15500, 20000, 18400, 16000),
        r3(10300, 20000, 15600, 20000, 18300, 16000),
    }};

    // Act
    const bool ok3 = smoothLUT(lut3.data(), lut3.size());

    // Assert
    ASSERT_TRUE(ok3);
    EXPECT_EQ(lut3[0].sensors[2].x, 18000);
    EXPECT_EQ(lut3[3].sensors[2].x, 18300);
    EXPECT_EQ(lut3[1].sensors[1].x, 15230); // 0.3*15000 + 0.4*15200 + 0.3*15500
    EXPECT_EQ(lut3[1].sensors[2].x, 18160);
}

TEST(PosSensorMathTest, InterpolateLUTRejectsInvalidInputsAndMismatchedCounts)
{
    // Arrange
    std::array<PosSensorReading, 2> lut = {{
        r2(20000, 20000, 18000, 16000),
        r2(20000, 20000, 17900, 16100),
    }};

    // Act
    const auto nullRes = interpolateLUTPosition(nullptr, 2, lut[0]);
    const auto tooShortRes = interpolateLUTPosition(lut.data(), 1, lut[0]);
    const auto mismatchRes = interpolateLUTPosition(lut.data(), 2, r3(20000, 20000, 20000, 20000, 18000, 16000));
    const auto outOfRangeRes = interpolateLUTPosition(lut.data(), 2, r2(SCALED_MAX + 1, 20000, 18000, 16000));

    // Assert
    EXPECT_FALSE(nullRes.has_value());
    EXPECT_FALSE(tooShortRes.has_value());
    EXPECT_FALSE(mismatchRes.has_value());
    EXPECT_FALSE(outOfRangeRes.has_value());
}

TEST(PosSensorMathTest, InterpolateLUTClampsBehindStartAndPastEnd)
{
    // Arrange - modeled directly on Run #5 bottom sensor curve near pos 0..3
    const std::array<PosSensorReading, 4> lut = {{
        r2(19940, 20020, 18680, 16100),
        r2(19940, 20020, 18550, 16150),
        r2(19950, 20020, 18410, 16250),
        r2(19940, 20020, 18270, 16400),
    }};
    const PosSensorReading behindZero = r2(19950, 20020, 19090, 15810);
    const PosSensorReading pastEnd = r2(19940, 20020, 17900, 16900);

    // Act
    const auto posBehind = interpolateLUTPosition(lut.data(), lut.size(), behindZero);
    const auto posPast = interpolateLUTPosition(lut.data(), lut.size(), pastEnd);

    // Assert
    ASSERT_TRUE(posBehind.has_value());
    EXPECT_FLOAT_EQ(*posBehind, 0.0f);
    ASSERT_TRUE(posPast.has_value());
    EXPECT_FLOAT_EQ(*posPast, 3.0f);
}

TEST(PosSensorMathTest, InterpolateLUTRejectsNoiseOnInactiveSensor)
{
    // Arrange
    const std::array<PosSensorReading, 5> lut = {{
        r2(20000, 20000, 18000, 16000),
        r2(20000, 20000, 18100, 16000),
        r2(20000, 20000, 18200, 16000),
        r2(20000, 20000, 18300, 16000),
        r2(20000, 20000, 18400, 16000),
    }};
    const PosSensorReading sample225 = r2(20300, 20500, 18225, 16000);
    const PosSensorReading sample200 = r2(20300, 20500, 18200, 16000);

    // Act
    const auto pos225 = interpolateLUTPosition(lut.data(), lut.size(), sample225);
    const auto pos200 = interpolateLUTPosition(lut.data(), lut.size(), sample200);

    // Assert
    ASSERT_TRUE(pos225.has_value());
    EXPECT_NEAR(*pos225, 2.25f, 0.01f);
    ASSERT_TRUE(pos200.has_value());
    EXPECT_NEAR(*pos200, 2.00f, 1e-4f);
}

TEST(PosSensorMathTest, InterpolateLUTActiveSensorAngleShiftIsKnownTradeoff)
{
    // Arrange
    const std::array<PosSensorReading, 5> lut = {{
        r2(20000, 20000, 18000, 16000),
        r2(20000, 20000, 18100, 16000),
        r2(20000, 20000, 18200, 16000),
        r2(20000, 20000, 18300, 16000),
        r2(20000, 20000, 18400, 16000),
    }};
    const PosSensorReading sample225 = r2(20000, 20000, 18225, 16300);
    const PosSensorReading sample200 = r2(20000, 20000, 18200, 16500);

    // Act
    const auto pos225 = interpolateLUTPosition(lut.data(), lut.size(), sample225);
    const auto pos200 = interpolateLUTPosition(lut.data(), lut.size(), sample200);

    // Assert
    ASSERT_TRUE(pos225.has_value());
    EXPECT_NEAR(*pos225, 0.87f, 0.02f);
    ASSERT_TRUE(pos200.has_value());
    EXPECT_NEAR(*pos200, 0.00f, 0.02f);
}

TEST(PosSensorMathTest, InterpolateLUTIsRobustToRadialMagnitudeScaling)
{
    // Arrange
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
    const PosSensorReading fartherSample = scaleReading(lut[4], 0.85f, 1.0f);
    const PosSensorReading warmSample = scaleReading(lut[3], 0.94f, 0.94f);

    // Act
    const auto posCloser = interpolateLUTPosition(lut.data(), lut.size(), closerSample);
    const auto posFarther = interpolateLUTPosition(lut.data(), lut.size(), fartherSample);
    const auto posWarm = interpolateLUTPosition(lut.data(), lut.size(), warmSample);

    // Assert
    ASSERT_TRUE(posCloser.has_value());
    EXPECT_NEAR(*posCloser, 4.0f, 0.45f);
    ASSERT_TRUE(posFarther.has_value());
    EXPECT_NEAR(*posFarther, 4.0f, 0.45f);
    ASSERT_TRUE(posWarm.has_value());
    EXPECT_NEAR(*posWarm, 3.0f, 0.25f);
}

TEST(PosSensorMathTest, InterpolateLUTIsMonotonicAlongHardwareArc)
{
    // Arrange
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
        // Act
        const auto pos = interpolateLUTPosition(lut.data(), lut.size(), lut[i]);

        // Assert
        ASSERT_TRUE(pos.has_value());
        EXPECT_NEAR(*pos, static_cast<float>(i), 1e-4f);
        EXPECT_GT(*pos, prevPos);
        prevPos = *pos;

        if (i + 1 < lut.size())
        {
            // Arrange
            const PosSensorReading mid = r2(static_cast<uint16_t>((lut[i].sensors[0].x + lut[i + 1].sensors[0].x) / 2),
                                            static_cast<uint16_t>((lut[i].sensors[0].z + lut[i + 1].sensors[0].z) / 2),
                                            static_cast<uint16_t>((lut[i].sensors[1].x + lut[i + 1].sensors[1].x) / 2),
                                            static_cast<uint16_t>((lut[i].sensors[1].z + lut[i + 1].sensors[1].z) / 2));

            // Act
            const auto midPos = interpolateLUTPosition(lut.data(), lut.size(), mid);

            // Assert
            ASSERT_TRUE(midPos.has_value());
            EXPECT_GT(*midPos, static_cast<float>(i) + 0.25f);
            EXPECT_LT(*midPos, static_cast<float>(i) + 0.75f);
        }
    }
}

TEST(PosSensorMathTest, InterpolateLUTSupportsThreeCollinearSensors)
{
    // Arrange - three-sensor arc (top, middle, bottom) simulating v0.3 handoff across middle sensor
    const std::array<PosSensorReading, 5> lut = {{
        r3(20010, 20010, 20400, 17000, 18500, 16000),
        r3(20050, 19900, 20800, 16200, 19200, 17500),
        r3(20150, 19500, 21200, 15600, 19700, 19000),
        r3(20400, 18500, 21600, 16200, 19900, 19700),
        r3(20900, 17200, 21900, 17200, 19980, 19950),
    }};

    for (size_t i = 0; i < lut.size(); ++i)
    {
        // Act
        const auto pos = interpolateLUTPosition(lut.data(), lut.size(), lut[i]);

        // Assert
        ASSERT_TRUE(pos.has_value());
        EXPECT_NEAR(*pos, static_cast<float>(i), 1e-4f);
    }

    // Arrange - midpoint between index 1 and 2
    const PosSensorReading mid = r3(20100, 19700, 21000, 15900, 19450, 18250);

    // Act
    const auto midPos = interpolateLUTPosition(lut.data(), lut.size(), mid);

    // Assert
    ASSERT_TRUE(midPos.has_value());
    EXPECT_GT(*midPos, 1.25f);
    EXPECT_LT(*midPos, 1.75f);
}

TEST(PosSensorMathTest, InterpolateLUTHandlesFlatDuplicateSegmentSafely)
{
    // Arrange
    const std::array<PosSensorReading, 3> lut = {{
        r2(20000, 20000, 18000, 16000),
        r2(20000, 20000, 18000, 16000),
        r2(20000, 20000, 18200, 16000),
    }};
    const PosSensorReading sample = r2(20000, 20000, 18000, 16000);

    // Act
    const auto pos = interpolateLUTPosition(lut.data(), lut.size(), sample);

    // Assert
    ASSERT_TRUE(pos.has_value());
    EXPECT_FALSE(std::isnan(*pos));
    EXPECT_GE(*pos, 0.0f);
    EXPECT_LE(*pos, 2.0f);
}

TEST(PosSensorMathTest, CompactPackedLUTFitsInSingleNvsSectorAndRoundTrips)
{
    // Arrange
    constexpr size_t FULL_LUT_ENTRIES = 301U;
    static_assert(packedLutByteSize(FULL_LUT_ENTRIES, 2U) == 2413U, "2-sensor compact LUT size mismatch");
    static_assert(packedLutByteSize(FULL_LUT_ENTRIES, 3U) == 3617U, "3-sensor compact LUT size mismatch");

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
    std::vector<PosSensorReading> unpacked(FULL_LUT_ENTRIES);

    // Act
    const bool packedOk = packLUT(lut3.data(), lut3.size(), 3U, packed.data(), packed.size());
    const int saveRc = settings_save_one("ibs/posLUT_test", packed.data(), packed.size());
    const bool unpackedOk = unpackLUT(packed.data(), packed.size(), 3U, unpacked.data(), unpacked.size());

    // Assert
    ASSERT_TRUE(packedOk);
    ASSERT_EQ(saveRc, 0);
    ASSERT_TRUE(unpackedOk);
    EXPECT_EQ(unpacked[0].sensorCount, 3U);
    EXPECT_EQ(unpacked[300].sensors[2].z, 23300U);

    // Act - reject mismatched expected sensor count
    const bool mismatchUnpackOk = unpackLUT(packed.data(), packed.size(), 2U, unpacked.data(), unpacked.size());

    // Assert
    EXPECT_FALSE(mismatchUnpackOk);

    // Arrange - corrupted mid-LUT entry (out-of-range channel > SCALED_MAX)
    std::vector<uint8_t> corrupted = packed;
    const uint16_t badVal = SCALED_MAX + 5U;
    std::memcpy(corrupted.data() + 1U + (150U * 3U * sizeof(MagAxisPair)), &badVal, sizeof(badVal));
    const uint32_t crc = crc32_ieee(corrupted.data(), corrupted.size() - sizeof(uint32_t)); // Only the value is wrong
    std::memcpy(corrupted.data() + corrupted.size() - sizeof(crc), &crc, sizeof(crc));

    // Act
    const bool corruptedUnpackOk = unpackLUT(corrupted.data(), corrupted.size(), 3U, unpacked.data(), unpacked.size());

    // Assert
    EXPECT_FALSE(corruptedUnpackOk);

    (void)settings_delete("ibs/posLUT_test");
}

TEST(PosSensorMathTest, unpackLut_Should_Refuse_When_AnyByteHasAFlippedBit)
{
    // Arrange
    constexpr size_t FULL_LUT_ENTRIES = 301U;
    std::vector<PosSensorReading> lut(FULL_LUT_ENTRIES);
    for (size_t i = 0U; i < lut.size(); ++i)
    {
        const auto offset = static_cast<uint16_t>(i);
        lut[i] =
            r3(18000U + offset, 19000U + offset, 20000U + offset, 21000U + offset, 22000U + offset, 23000U + offset);
    }
    std::vector<uint8_t> packed(packedLutByteSize(FULL_LUT_ENTRIES, 3U), 0U);
    ASSERT_TRUE(packLUT(lut.data(), lut.size(), 3U, packed.data(), packed.size()));

    for (size_t i = 0U; i < packed.size(); ++i)
    {
        // Act: the lowest bit changes a reading by 0.1 G, which is still a possible value
        packed[i] ^= 0x01U;
        const bool accepted = unpackLUT(packed.data(), packed.size(), 3U, lut.data(), lut.size());
        packed[i] ^= 0x01U;

        // Assert
        ASSERT_FALSE(accepted) << "byte " << i;
    }
    EXPECT_TRUE(unpackLUT(packed.data(), packed.size(), 3U, lut.data(), lut.size()));
}

namespace
{
    std::vector<PosSensorReading> makeSyntheticThreeSensorDipoleLut(size_t entries = 301U)
    {
        // Collinear 3-sensor dipole sweep: peaks at u = 260 (top), 150 (middle), 40 (bottom)
        constexpr std::array<float, 3> sensorCenters = {260.0f, 150.0f, 40.0f};
        constexpr float standoffU = 45.0f;
        constexpr float peakGauss = 450.0f;

        std::vector<PosSensorReading> lut(entries);
        for (size_t i = 0U; i < entries; ++i)
        {
            PosSensorReading reading{};
            reading.sensorCount = 3U;
            const float u = static_cast<float>(i);
            for (size_t s = 0U; s < 3U; ++s)
            {
                const float dz = u - sensorCenters[s];
                const float r2 = dz * dz + standoffU * standoffU;
                const float norm = (standoffU * standoffU) / r2;
                const float bx = peakGauss * norm;
                const float bz = peakGauss * (dz * standoffU) / r2;
                reading.sensors[s].x =
                    static_cast<uint16_t>(std::clamp(std::lround((bx + GAUSS_OFFSET) * GAUSS_SCALE), 1L, 39999L));
                reading.sensors[s].z =
                    static_cast<uint16_t>(std::clamp(std::lround((bz + GAUSS_OFFSET) * GAUSS_SCALE), 1L, 39999L));
            }
            lut[i] = reading;
        }
        return lut;
    }
} // namespace

TEST(PosSensorMathTest, ValidateCalibrationLutPassesValidThreeSensorDipoleSweep)
{
    // Arrange
    const auto lut = makeSyntheticThreeSensorDipoleLut();

    // Act
    const CalibrationSelfTestResult res = validateCalibrationLUT(lut.data(), lut.size(), 3U);

    // Assert
    EXPECT_TRUE(res.passed);
    EXPECT_EQ(res.reason, CalibrationFailReason::NONE);
    EXPECT_LE(res.p95StepJitterPct, MAX_CALIBRATION_P95_JITTER_PCT);
    EXPECT_GE(res.minPeakGauss, MIN_CALIBRATION_PEAK_GAUSS);
    EXPECT_GE(res.minSpanGauss, MIN_CALIBRATION_SPAN_GAUSS);
}

TEST(PosSensorMathTest, ValidateCalibrationLutRejectsInvalidInputsAndSensorMismatch)
{
    // Arrange
    auto lut = makeSyntheticThreeSensorDipoleLut();

    // Act & Assert — null, tiny, bad sensor count
    EXPECT_EQ(validateCalibrationLUT(nullptr, lut.size(), 3U).reason, CalibrationFailReason::INVALID_INPUT);
    EXPECT_EQ(validateCalibrationLUT(lut.data(), 1U, 3U).reason, CalibrationFailReason::INVALID_INPUT);
    EXPECT_EQ(validateCalibrationLUT(lut.data(), lut.size(), 1U).reason, CalibrationFailReason::INVALID_INPUT);
    EXPECT_EQ(validateCalibrationLUT(lut.data(), lut.size(), 4U).reason, CalibrationFailReason::INVALID_INPUT);

    // Sensor count mismatch at entry 12
    lut[12].sensorCount = 2U;
    const auto mismatch = validateCalibrationLUT(lut.data(), lut.size(), 3U);
    EXPECT_FALSE(mismatch.passed);
    EXPECT_EQ(mismatch.reason, CalibrationFailReason::SENSOR_COUNT_MISMATCH);
    EXPECT_EQ(mismatch.failingPositionIndex, 12U);

    // Zero reading at entry 12
    lut[12] = PosSensorReading{};
    lut[12].sensorCount = 3U;
    const auto zeroEntry = validateCalibrationLUT(lut.data(), lut.size(), 3U);
    EXPECT_FALSE(zeroEntry.passed);
    EXPECT_EQ(zeroEntry.reason, CalibrationFailReason::INVALID_INPUT);
}

TEST(PosSensorMathTest, ValidateCalibrationLutRejectsWeakFrozenSaturatedOrSwappedSensors)
{
    // Arrange & Act — Weak magnet on sensor 1 (< 50 G)
    auto weakLut = makeSyntheticThreeSensorDipoleLut();
    for (auto &entry : weakLut)
    {
        entry.sensors[1].x = 20050U; // 5 G
        entry.sensors[1].z = 20020U;
    }
    const auto weakRes = validateCalibrationLUT(weakLut.data(), weakLut.size(), 3U);
    EXPECT_FALSE(weakRes.passed);
    EXPECT_EQ(weakRes.reason, CalibrationFailReason::WEAK_MAGNET_SIGNAL);
    EXPECT_EQ(weakRes.failingSensorIndex, 1U);

    // Arrange & Act — Frozen sensor 2 (constant 200 G, 0 G span)
    auto frozenLut = makeSyntheticThreeSensorDipoleLut();
    for (auto &entry : frozenLut)
    {
        entry.sensors[2].x = 22000U;
        entry.sensors[2].z = 20000U;
    }
    const auto frozenRes = validateCalibrationLUT(frozenLut.data(), frozenLut.size(), 3U);
    EXPECT_FALSE(frozenRes.passed);
    EXPECT_EQ(frozenRes.reason, CalibrationFailReason::INSUFFICIENT_SENSOR_SPAN);
    EXPECT_EQ(frozenRes.failingSensorIndex, 2U);

    // Arrange & Act — Saturated/railed sensor 0 (> 50% at SCALED_MAX)
    auto satLut = makeSyntheticThreeSensorDipoleLut();
    for (size_t i = 0U; i < 200U; ++i)
    {
        satLut[i].sensors[0].x = SCALED_MAX;
    }
    const auto satRes = validateCalibrationLUT(satLut.data(), satLut.size(), 3U);
    EXPECT_FALSE(satRes.passed);
    EXPECT_EQ(satRes.reason, CalibrationFailReason::SATURATED_SENSOR);
    EXPECT_EQ(satRes.failingSensorIndex, 0U);

    // Arrange & Act — Swapped sensor addresses (middle and top swapped -> non-monotonic peak order)
    auto swappedLut = makeSyntheticThreeSensorDipoleLut();
    for (auto &entry : swappedLut)
    {
        std::swap(entry.sensors[0], entry.sensors[1]);
    }
    const auto swappedRes = validateCalibrationLUT(swappedLut.data(), swappedLut.size(), 3U);
    EXPECT_FALSE(swappedRes.passed);
    EXPECT_EQ(swappedRes.reason, CalibrationFailReason::NON_MONOTONIC_SENSOR_ORDER);
}

TEST(PosSensorMathTest, ValidateCalibrationLutRejectsStalledStrokeAndExcessiveStickSlipJitter)
{
    // Arrange & Act — Stalled/duplicated adjacent entry
    auto stalledLut = makeSyntheticThreeSensorDipoleLut();
    stalledLut[100] = stalledLut[99];
    const auto stalledRes = validateCalibrationLUT(stalledLut.data(), stalledLut.size(), 3U);
    EXPECT_FALSE(stalledRes.passed);
    EXPECT_EQ(stalledRes.reason, CalibrationFailReason::NON_MONOTONIC_STROKE);
    EXPECT_EQ(stalledRes.failingPositionIndex, 99U);

    // Arrange & Act — Alternating stick-slip jitter (> 20% p95)
    auto jitterLut = makeSyntheticThreeSensorDipoleLut();
    const auto cleanLut = jitterLut;
    for (size_t i = 2U; i + 2U < jitterLut.size(); i += 2U)
    {
        // Pull every even point 40% toward its previous neighbor -> alternating 0.6x / 1.4x steps (~40% jitter)
        for (size_t s = 0U; s < 3U; ++s)
        {
            jitterLut[i].sensors[s].x = static_cast<uint16_t>(
                std::lround(0.4f * cleanLut[i - 1U].sensors[s].x + 0.6f * cleanLut[i].sensors[s].x));
            jitterLut[i].sensors[s].z = static_cast<uint16_t>(
                std::lround(0.4f * cleanLut[i - 1U].sensors[s].z + 0.6f * cleanLut[i].sensors[s].z));
        }
    }
    const auto jitterRes = validateCalibrationLUT(jitterLut.data(), jitterLut.size(), 3U);
    EXPECT_FALSE(jitterRes.passed);
    EXPECT_EQ(jitterRes.reason, CalibrationFailReason::EXCESSIVE_STEP_JITTER);
    EXPECT_GT(jitterRes.p95StepJitterPct, MAX_CALIBRATION_P95_JITTER_PCT);
}

TEST(PosSensorMathTest, ValidateCalibrationLutBenchLimitOnlyRelaxesJitter)
{
    // Arrange - alternating 0.88x / 1.12x steps (0.24 / 0.88 = ~27% jitter, as measured on v0.2 hardware)
    const auto cleanLut = makeSyntheticThreeSensorDipoleLut();
    auto jitterLut = cleanLut;
    for (size_t i = 2U; i + 2U < jitterLut.size(); i += 2U)
    {
        for (size_t s = 0U; s < 3U; ++s)
        {
            jitterLut[i].sensors[s].x = static_cast<uint16_t>(
                std::lround(0.12f * cleanLut[i - 1U].sensors[s].x + 0.88f * cleanLut[i].sensors[s].x));
            jitterLut[i].sensors[s].z = static_cast<uint16_t>(
                std::lround(0.12f * cleanLut[i - 1U].sensors[s].z + 0.88f * cleanLut[i].sensors[s].z));
        }
    }
    auto stalledLut = cleanLut;
    stalledLut[100] = stalledLut[99];

    // Act
    const auto strictRes = validateCalibrationLUT(jitterLut.data(), jitterLut.size(), 3U);
    const auto benchRes =
        validateCalibrationLUT(jitterLut.data(), jitterLut.size(), 3U, BENCH_CALIBRATION_P95_JITTER_PCT);
    const auto stalledRes =
        validateCalibrationLUT(stalledLut.data(), stalledLut.size(), 3U, BENCH_CALIBRATION_P95_JITTER_PCT);
    const auto badLimitRes = validateCalibrationLUT(cleanLut.data(), cleanLut.size(), 3U, 0.0f);

    // Assert
    EXPECT_EQ(strictRes.reason, CalibrationFailReason::EXCESSIVE_STEP_JITTER);
    EXPECT_TRUE(benchRes.passed);
    EXPECT_EQ(stalledRes.reason, CalibrationFailReason::NON_MONOTONIC_STROKE);
    EXPECT_EQ(badLimitRes.reason, CalibrationFailReason::INVALID_INPUT);
}

TEST(PosSensorMathTest, ValidateCalibrationLutRejectsReversedMidStrokeOnRawAndSmoothedTables)
{
    // Arrange — reverse indices 70..100 inclusive in a valid 3-sensor dipole sweep
    auto foldedLut = makeSyntheticThreeSensorDipoleLut();
    std::reverse(foldedLut.begin() + 70, foldedLut.begin() + 101);

    // Act
    const auto rawRes = validateCalibrationLUT(foldedLut.data(), foldedLut.size(), 3U);
    ASSERT_TRUE(smoothLUT(foldedLut.data(), foldedLut.size()));
    const auto smoothedRes = validateCalibrationLUT(foldedLut.data(), foldedLut.size(), 3U);

    // Assert
    EXPECT_FALSE(rawRes.passed);
    EXPECT_EQ(rawRes.reason, CalibrationFailReason::NON_MONOTONIC_STROKE);
    EXPECT_FALSE(smoothedRes.passed);
    EXPECT_EQ(smoothedRes.reason, CalibrationFailReason::NON_MONOTONIC_STROKE);
}

TEST(PosSensorMathTest, ValidateCalibrationLutRejectsTmag5273HardwareRailSaturationBothPolarities)
{
    // Arrange & Act — positive TMAG5273 x2 rail (+1330 G => 33300) for 175/301 samples
    auto posSatLut = makeSyntheticThreeSensorDipoleLut();
    for (size_t i = 0U; i < 175U; ++i)
    {
        posSatLut[i].sensors[2].x = 33300U;
    }
    const auto posRawRes = validateCalibrationLUT(posSatLut.data(), posSatLut.size(), 3U);
    ASSERT_TRUE(smoothLUT(posSatLut.data(), posSatLut.size()));
    const auto posSmoothRes = validateCalibrationLUT(posSatLut.data(), posSatLut.size(), 3U);

    // Assert
    EXPECT_FALSE(posRawRes.passed);
    EXPECT_EQ(posRawRes.reason, CalibrationFailReason::SATURATED_SENSOR);
    EXPECT_EQ(posRawRes.failingSensorIndex, 2U);
    EXPECT_FALSE(posSmoothRes.passed);
    EXPECT_EQ(posSmoothRes.reason, CalibrationFailReason::SATURATED_SENSOR);
    EXPECT_EQ(posSmoothRes.failingSensorIndex, 2U);

    // Arrange & Act — negative TMAG5273 x2 rail (-1330 G => 6700) for 175/301 samples
    auto negSatLut = makeSyntheticThreeSensorDipoleLut();
    for (size_t i = 0U; i < 175U; ++i)
    {
        negSatLut[i].sensors[2].z = 6700U;
    }
    const auto negRawRes = validateCalibrationLUT(negSatLut.data(), negSatLut.size(), 3U);
    ASSERT_TRUE(smoothLUT(negSatLut.data(), negSatLut.size()));
    const auto negSmoothRes = validateCalibrationLUT(negSatLut.data(), negSatLut.size(), 3U);

    // Assert
    EXPECT_FALSE(negRawRes.passed);
    EXPECT_EQ(negRawRes.reason, CalibrationFailReason::SATURATED_SENSOR);
    EXPECT_EQ(negRawRes.failingSensorIndex, 2U);
    EXPECT_FALSE(negSmoothRes.passed);
    EXPECT_EQ(negSmoothRes.reason, CalibrationFailReason::SATURATED_SENSOR);
    EXPECT_EQ(negSmoothRes.failingSensorIndex, 2U);
}

TEST(PosSensorMathTest, EstimatePositionReturnsLowResidualAndNoAnomalyOnCleanDipoleSamples)
{
    // Arrange
    const auto lut = makeSyntheticThreeSensorDipoleLut();
    const PosSensorReading onLut = lut[150];
    const PosSensorReading midSample = r3(static_cast<uint16_t>((lut[150].sensors[0].x + lut[151].sensors[0].x) / 2U),
                                          static_cast<uint16_t>((lut[150].sensors[0].z + lut[151].sensors[0].z) / 2U),
                                          static_cast<uint16_t>((lut[150].sensors[1].x + lut[151].sensors[1].x) / 2U),
                                          static_cast<uint16_t>((lut[150].sensors[1].z + lut[151].sensors[1].z) / 2U),
                                          static_cast<uint16_t>((lut[150].sensors[2].x + lut[151].sensors[2].x) / 2U),
                                          static_cast<uint16_t>((lut[150].sensors[2].z + lut[151].sensors[2].z) / 2U));

    // Act
    const auto estExact = estimatePosition(lut.data(), lut.size(), onLut);
    const auto estMid = estimatePosition(lut.data(), lut.size(), midSample);

    // Assert
    ASSERT_TRUE(estExact.has_value());
    EXPECT_NEAR(estExact->positionUnits, 150.0f, 1e-4f);
    EXPECT_NEAR(estExact->featureResidual, 0.0f, 1e-4f);
    EXPECT_FALSE(estExact->magneticAnomaly);

    ASSERT_TRUE(estMid.has_value());
    EXPECT_NEAR(estMid->positionUnits, 150.5f, 0.05f);
    EXPECT_LT(estMid->featureResidual, MAX_NORMAL_FEATURE_RESIDUAL);
    EXPECT_FALSE(estMid->magneticAnomaly);
}

TEST(PosSensorMathTest, EstimatePositionFlagsAxisSaturationAndEnvelopeExceeded)
{
    // Arrange
    const auto lut = makeSyntheticThreeSensorDipoleLut();

    // Positive rail saturation (+1320 G => 33200)
    PosSensorReading posSat = lut[150];
    posSat.sensors[1].x = 33200U;

    // Negative rail saturation (-1320 G => 6800)
    PosSensorReading negSat = lut[150];
    negSat.sensors[0].z = 6800U;

    // Above 900 G envelope without hitting 1320 G rail: Bx = 700 G, Bz = 700 G => |B| ~= 990 G
    PosSensorReading highMag = lut[150];
    highMag.sensors[2].x = 27000U;
    highMag.sensors[2].z = 27000U;

    // Act
    const auto estPosSat = estimatePosition(lut.data(), lut.size(), posSat);
    const auto estNegSat = estimatePosition(lut.data(), lut.size(), negSat);
    const auto estHighMag = estimatePosition(lut.data(), lut.size(), highMag);

    // Assert
    ASSERT_TRUE(estPosSat.has_value());
    EXPECT_TRUE(estPosSat->magneticAnomaly);

    ASSERT_TRUE(estNegSat.has_value());
    EXPECT_TRUE(estNegSat->magneticAnomaly);

    ASSERT_TRUE(estHighMag.has_value());
    EXPECT_TRUE(estHighMag->magneticAnomaly);
}

TEST(PosSensorMathTest, EstimatePositionFlagsOffLutStrayMagneticField)
{
    // Arrange — add a uniform +250 G external field on Z to all 3 sensors (well below 900 G envelope)
    const auto lut = makeSyntheticThreeSensorDipoleLut();
    PosSensorReading straySample = lut[150];
    for (size_t s = 0U; s < 3U; ++s)
    {
        straySample.sensors[s].z = static_cast<uint16_t>(straySample.sensors[s].z + 2500U);
    }

    // Act
    const auto estStray = estimatePosition(lut.data(), lut.size(), straySample);

    // Assert
    ASSERT_TRUE(estStray.has_value());
    EXPECT_GT(estStray->featureResidual, MAX_NORMAL_FEATURE_RESIDUAL);
    EXPECT_TRUE(estStray->magneticAnomaly);
}

TEST(PosSensorMathTest, EstimatePositionRejectsInvalidInputs)
{
    // Arrange
    const auto lut = makeSyntheticThreeSensorDipoleLut(5U);

    // Act
    const auto nullRes = estimatePosition(nullptr, lut.size(), lut[0]);
    const auto shortRes = estimatePosition(lut.data(), 1U, lut[0]);
    const auto mismatchRes = estimatePosition(lut.data(), lut.size(), r2(20000, 20000, 20000, 20000));
    const auto badChannelRes =
        estimatePosition(lut.data(), lut.size(), r3(SCALED_MAX + 1U, 20000, 20000, 20000, 20000, 20000));

    // Assert
    EXPECT_FALSE(nullRes.has_value());
    EXPECT_FALSE(shortRes.has_value());
    EXPECT_FALSE(mismatchRes.has_value());
    EXPECT_FALSE(badChannelRes.has_value());
}
