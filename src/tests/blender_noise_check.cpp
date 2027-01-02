/***************************************************************************
 *   This file is part of LuxRender.                                       *
 *                                                                         *
 *   To the extent possible under law, the author(s) have dedicated all    *
 *   copyright and related neighboring rights to the below code to the     *
 *   public domain worldwide. The below code is distributed without any    *
 *   warranty.                                                             *
 *                                                                         *
 *   See: <https://creativecommons.org/publicdomain/zero/1.0/>             *
 *                                                                         *
 ***************************************************************************/

// Regression checks for the Blender noise core in core/blender_noise.*.
// The core is a bit-faithful scalar port of legacy luxrays
// blender_noiselib.cpp, so the oracle is golden bit patterns captured from
// legacy (blender_noise_golden.h) — unlike core/noise.h, which was hashed
// differently and can only be checked structurally. Covers:
//   1. BLI_gNoise / BLI_gTurbulence over all ten bases, soft/hard,
//      noisesize 0 and nonzero.
//   2. The full musgrave family + mg_VLNoise basis pairs.
//   3. voronoi da[0]/da[3] over the six non-general metrics, pa[0..2],
//      cellNoiseV.
//   4. Determinism across repeated calls.
//   5. Documented divergence: general MINKOWSKI with no winning cell —
//      legacy read uninitialized stack (UB); the port returns 0.
//   6. Range sanity: gNoise/gTurbulence stay in their analytic bounds.

#include "core/blender_noise.h"
#include "tests/blender_noise_golden.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>

using lux2::blender::BLI_gNoise;
using lux2::blender::BLI_gTurbulence;
using lux2::blender::BlenderNoiseBasis;
using lux2::blender::cellNoiseV;
using lux2::blender::DistanceMetric;
using lux2::blender::mg_fBm;
using lux2::blender::mg_HeteroTerrain;
using lux2::blender::mg_HybridMultiFractal;
using lux2::blender::mg_MultiFractal;
using lux2::blender::mg_RidgedMultiFractal;
using lux2::blender::mg_VLNoise;
using lux2::blender::voronoi;

namespace
{

int g_failures = 0;

unsigned
Bits(float f)
{
    unsigned u;
    std::memcpy(&u, &f, 4);
    return u;
}

void
Check(bool cond, const char *what)
{
    if (!cond)
        {
            std::cerr << "  FAIL: " << what << std::endl;
            ++g_failures;
        }
}

// Compare a golden row against f(i) for each sample point.
template <typename F>
void
CheckRow(const unsigned *golden, const char *what, const F &f)
{
    for (int i = 0; i < kGoldenN; ++i)
        {
            const float a = f(kGoldenPts[i][0], kGoldenPts[i][1],
                              kGoldenPts[i][2]);
            if (Bits(a) != golden[i])
                {
                    std::cerr << "  FAIL: " << what << " point " << i
                              << ": got 0x" << std::hex << Bits(a)
                              << " want 0x" << golden[i] << std::dec
                              << std::endl;
                    ++g_failures;
                    return;
                }
        }
}

// As CheckRow, for golden arrays holding xyz triples interleaved per point.
// f(x, y, z, out) fills out[0..2].
template <typename F>
void
CheckRow3(const unsigned *golden, const char *what, const F &f)
{
    for (int i = 0; i < kGoldenN; ++i)
        {
            float out[3];
            f(kGoldenPts[i][0], kGoldenPts[i][1], kGoldenPts[i][2], out);
            for (int c = 0; c < 3; ++c)
                if (Bits(out[c]) != golden[3 * i + c])
                    {
                        std::cerr << "  FAIL: " << what << " point " << i
                                  << " component " << c << ": got 0x"
                                  << std::hex << Bits(out[c]) << " want 0x"
                                  << golden[3 * i + c] << std::dec
                                  << std::endl;
                        ++g_failures;
                        return;
                    }
        }
}

// -----------------------------------------------------------------------
// 1-3. Golden rows.
// -----------------------------------------------------------------------
constexpr int kBases = lux2::blender::CELL_NOISE + 1;

const unsigned *kGNoiseSoft[kBases] = { kGNoiseSoft0, kGNoiseSoft1,
    kGNoiseSoft2, kGNoiseSoft3, kGNoiseSoft4, kGNoiseSoft5, kGNoiseSoft6,
    kGNoiseSoft7, kGNoiseSoft8, kGNoiseSoft9 };
const unsigned *kGNoiseHard[kBases] = { kGNoiseHard0, kGNoiseHard1,
    kGNoiseHard2, kGNoiseHard3, kGNoiseHard4, kGNoiseHard5, kGNoiseHard6,
    kGNoiseHard7, kGNoiseHard8, kGNoiseHard9 };
const unsigned *kGTurb3[kBases] = { kGTurb3_0, kGTurb3_1, kGTurb3_2,
    kGTurb3_3, kGTurb3_4, kGTurb3_5, kGTurb3_6, kGTurb3_7, kGTurb3_8,
    kGTurb3_9 };
const unsigned *kGTurb5H[kBases] = { kGTurb5H0, kGTurb5H1, kGTurb5H2,
    kGTurb5H3, kGTurb5H4, kGTurb5H5, kGTurb5H6, kGTurb5H7, kGTurb5H8,
    kGTurb5H9 };
const unsigned *kFbm[kBases] = { kFbm0, kFbm1, kFbm2, kFbm3, kFbm4, kFbm5,
    kFbm6, kFbm7, kFbm8, kFbm9 };
const unsigned *kMf[kBases] = { kMf0, kMf1, kMf2, kMf3, kMf4, kMf5, kMf6,
    kMf7, kMf8, kMf9 };
const unsigned *kHt[kBases] = { kHt0, kHt1, kHt2, kHt3, kHt4, kHt5, kHt6,
    kHt7, kHt8, kHt9 };
const unsigned *kHmf[kBases] = { kHmf0, kHmf1, kHmf2, kHmf3, kHmf4, kHmf5,
    kHmf6, kHmf7, kHmf8, kHmf9 };
const unsigned *kRmf[kBases] = { kRmf0, kRmf1, kRmf2, kRmf3, kRmf4, kRmf5,
    kRmf6, kRmf7, kRmf8, kRmf9 };
const unsigned *kVor0[lux2::blender::MINKOWSKI_FOUR + 1] = { kVor0_0,
    kVor0_1, kVor0_2, kVor0_3, kVor0_4, kVor0_5 };
const unsigned *kVor3[lux2::blender::MINKOWSKI_FOUR + 1] = { kVor3_0,
    kVor3_1, kVor3_2, kVor3_3, kVor3_4, kVor3_5 };

void
CheckGolden()
{
    for (int b = 0; b <= lux2::blender::CELL_NOISE; ++b)
        {
            const auto basis = static_cast<BlenderNoiseBasis>(b);
            char tag[64];
            std::snprintf(tag, sizeof tag, "gNoise soft basis %d", b);
            CheckRow(kGNoiseSoft[b], tag,
                [&](float x, float y, float z)
                { return BLI_gNoise(0.7f, x, y, z, 0, basis); });
            std::snprintf(tag, sizeof tag, "gNoise hard basis %d", b);
            CheckRow(kGNoiseHard[b], tag,
                [&](float x, float y, float z)
                { return BLI_gNoise(2.3f, x, y, z, 1, basis); });
            std::snprintf(tag, sizeof tag, "gTurbulence oct3 basis %d", b);
            CheckRow(kGTurb3[b], tag,
                [&](float x, float y, float z)
                { return BLI_gTurbulence(1.3f, x, y, z, 3, 0, basis); });
            std::snprintf(tag, sizeof tag,
                "gTurbulence oct5 hard size0 basis %d", b);
            CheckRow(kGTurb5H[b], tag,
                [&](float x, float y, float z)
                { return BLI_gTurbulence(0.f, x, y, z, 5, 1, basis); });
            std::snprintf(tag, sizeof tag, "mg_fBm basis %d", b);
            CheckRow(kFbm[b], tag,
                [&](float x, float y, float z)
                { return mg_fBm(x, y, z, .65f, 2.1f, 6.3f, basis); });
            std::snprintf(tag, sizeof tag, "mg_MultiFractal basis %d", b);
            CheckRow(kMf[b], tag,
                [&](float x, float y, float z)
                { return mg_MultiFractal(x, y, z, .65f, 2.1f, 6.3f, basis); });
            std::snprintf(tag, sizeof tag, "mg_HeteroTerrain basis %d", b);
            CheckRow(kHt[b], tag,
                [&](float x, float y, float z)
                {
                    return mg_HeteroTerrain(x, y, z, .65f, 2.1f, 6.3f, .8f,
                        basis);
                });
            std::snprintf(tag, sizeof tag,
                "mg_HybridMultiFractal basis %d", b);
            CheckRow(kHmf[b], tag,
                [&](float x, float y, float z)
                {
                    return mg_HybridMultiFractal(x, y, z, .65f, 2.1f, 6.3f,
                        .8f, 1.7f, basis);
                });
            std::snprintf(tag, sizeof tag,
                "mg_RidgedMultiFractal basis %d", b);
            CheckRow(kRmf[b], tag,
                [&](float x, float y, float z)
                {
                    return mg_RidgedMultiFractal(x, y, z, .65f, 2.1f, 6.3f,
                        .8f, 1.7f, basis);
                });
        }

    const int pairs[3][2] = { { 0, 0 }, { 1, 3 }, { 7, 9 } };
    for (int i = 0; i < 3; ++i)
        {
            const auto n1 = static_cast<BlenderNoiseBasis>(pairs[i][0]);
            const auto n2 = static_cast<BlenderNoiseBasis>(pairs[i][1]);
            char tag[64];
            std::snprintf(tag, sizeof tag, "mg_VLNoise pair %d", i);
            CheckRow(i == 0 ? kVl0 : i == 1 ? kVl1 : kVl2, tag,
                [&](float x, float y, float z)
                { return mg_VLNoise(x, y, z, 2.5f, n1, n2); });
        }

    for (int m = 0; m <= lux2::blender::MINKOWSKI_FOUR; ++m)
        {
            const auto metric = static_cast<DistanceMetric>(m);
            char tag[64];
            std::snprintf(tag, sizeof tag, "voronoi da0 metric %d", m);
            CheckRow(kVor0[m], tag,
                [&](float x, float y, float z)
                {
                    float da[4], pa[12];
                    voronoi(x, y, z, da, pa, 3.7f, metric);
                    return da[0];
                });
            std::snprintf(tag, sizeof tag, "voronoi da3 metric %d", m);
            CheckRow(kVor3[m], tag,
                [&](float x, float y, float z)
                {
                    float da[4], pa[12];
                    voronoi(x, y, z, da, pa, 3.7f, metric);
                    return da[3];
                });
        }
    CheckRow3(kVorPa, "voronoi pa0..2",
        [](float x, float y, float z, float *out)
        {
            float da[4], pa[12];
            voronoi(x, y, z, da, pa, 3.7f,
                lux2::blender::ACTUAL_DISTANCE);
            std::memcpy(out, pa, 3 * sizeof(float));
        });
    CheckRow3(kCellV, "cellNoiseV",
        [](float x, float y, float z, float *out)
        { cellNoiseV(x, y, z, out); });
}

// -----------------------------------------------------------------------
// 4. Determinism.
// -----------------------------------------------------------------------
void
CheckDeterminism()
{
    const float x = 12.5f, y = -77.25f, z = 3.125f;
    bool same = true;
    for (int i = 0; i < 16; ++i)
        {
            if (BLI_gNoise(1.f, x, y, z, 0, lux2::blender::BLENDER_ORIGINAL)
                != BLI_gNoise(1.f, x, y, z, 0,
                       lux2::blender::BLENDER_ORIGINAL))
                same = false;
            if (BLI_gTurbulence(1.f, x, y, z, 4, 0,
                    lux2::blender::IMPROVED_PERLIN)
                != BLI_gTurbulence(1.f, x, y, z, 4, 0,
                       lux2::blender::IMPROVED_PERLIN))
                same = false;
        }
    Check(same, "noise calls are deterministic (no hidden state)");
}

// -----------------------------------------------------------------------
// 5. Documented divergence: general MINKOWSKI unfilled slots.
// -----------------------------------------------------------------------
void
CheckMinkowskiZeroFill()
{
    // A tiny exponent makes every cell distance overflow to inf, so no cell
    // ever beats the 1e10 sentinel. Legacy left pa indeterminate (UB); the
    // port must return deterministic zeros and the untouched sentinel.
    float da[4], pa[12];
    voronoi(1.5f, 2.5f, 3.5f, da, pa, 1e-6f, lux2::blender::MINKOWSKI);
    bool zeros = true;
    for (int i = 0; i < 12; ++i)
        if (pa[i] != 0.f)
            zeros = false;
    Check(zeros, "general MINKOWSKI unfilled pa slots are 0 (legacy UB)");
    Check(da[0] == 1e10f, "general MINKOWSKI unfilled da keeps sentinel");
}

// -----------------------------------------------------------------------
// 6. Range sanity.
// -----------------------------------------------------------------------
void
CheckRanges()
{
    // gNoise soft/hard is in [0,1] for the unit-range bases (blender
    // original, both Perlins, cell noise). The voronoi-family bases return
    // raw distances and are unbounded above — legacy does not clamp either.
    // gTurbulence with oct o normalizes by (2^o)/(2^(o+1)-1), so with
    // t in [0,1] per octave the sum is <= 1.
    static const int kUnitBases[] = { lux2::blender::BLENDER_ORIGINAL,
        lux2::blender::ORIGINAL_PERLIN, lux2::blender::IMPROVED_PERLIN,
        lux2::blender::CELL_NOISE };
    bool ok = true;
    for (int i = 0; i < 4096; ++i)
        {
            const float x = float(i % 61) * 3.7f - 100.f;
            const float y = float((i / 61) % 53) * 5.1f - 100.f;
            const float z = float(i % 17) * 11.3f - 90.f;
            for (int b : kUnitBases)
                {
                    const auto basis = static_cast<BlenderNoiseBasis>(b);
                    const float a = BLI_gNoise(1.7f, x, y, z, 0, basis);
                    const float h = BLI_gNoise(1.7f, x, y, z, 1, basis);
                    if (!(a >= 0.f && a <= 1.f))
                        ok = false;
                    if (!(h >= 0.f && h <= 1.f))
                        ok = false;
                }
            const float t = BLI_gTurbulence(1.7f, x, y, z, 3, 0,
                lux2::blender::BLENDER_ORIGINAL);
            if (!(t >= 0.f && t <= 1.f))
                ok = false;
        }
    Check(ok, "unit-basis gNoise in [0,1], gTurbulence in [0,1]");
}

} // namespace

int
main()
{
    CheckGolden();
    CheckDeterminism();
    CheckMinkowskiZeroFill();
    CheckRanges();

    if (g_failures == 0)
        {
            std::cout << "blender_noisecheck: all checks passed"
                      << std::endl;
            return 0;
        }
    std::cerr << "blender_noisecheck: " << g_failures << " failures"
              << std::endl;
    return 1;
}
