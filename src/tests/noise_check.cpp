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

// Structural / self-consistency checks for the shared Perlin core in
// core/noise.h (FastNoise2-style prime hash, legacy Grad + octave math).
// The core is NOT bit-comparable to legacy (the hash changed), so the oracle
// here is structural, not a legacy diff. Covers:
//   1. Determinism + lattice decorrelation.
//   2. Range bounds (Noise, FBm, Turbulence via geometric series).
//   3. C1 continuity + zero-at-lattice-corner.
//   4. Turbulence >= 0 everywhere.
//   5. Scalar x packet: every lane equals a per-lane scalar recomputation.
//   6. Inactive-lane garbage safety (poisoned lanes don't perturb active).
//   7. Octave monotonicity (FBm variance grows with octave count).
//   8. 2D path: continuity + zero-at-corner + scalar x packet.

#include "core/noise.h"
#include "core/math/vecp.h"
#include "core/math/geometry.h"

#include <cmath>
#include <iostream>
#include <limits>
#include <random>
#include <vector>

using namespace lux2;

namespace
{

int g_failures = 0;

void
Check(bool cond, const char *what)
{
    if (!cond)
        {
            std::cerr << "  FAIL: " << what << std::endl;
            ++g_failures;
        }
    else
        {
            std::cout << "  ok:   " << what << std::endl;
        }
}

// Fill a FloatP with pseudo-random values in [lo, hi).
FloatP
RandPacket(std::mt19937 &rng, float lo, float hi)
{
    std::uniform_real_distribution<float> d(lo, hi);
    FloatP r;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            r[i] = d(rng);
        }
    return r;
}

// -----------------------------------------------------------------------
// 1. Determinism + decorrelation.
// -----------------------------------------------------------------------
void
CheckDeterminism()
{
    std::mt19937 rng(0xC0FFEE);
    FloatP x = RandPacket(rng, -50.f, 50.f);
    FloatP y = RandPacket(rng, -50.f, 50.f);
    FloatP z = RandPacket(rng, -50.f, 50.f);

    FloatP a = noise::Noise(x, y, z);
    FloatP b = noise::Noise(x, y, z);
    bool same = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            if (a[i] != b[i])
                same = false;
        }
    Check(same, "Noise is deterministic across calls");

    // Decorrelation: noise at far-apart points should not track. Compute the
    // Pearson correlation between Noise(p) and Noise(p + big offset).
    FloatP off = RandPacket(rng, 500.f, 1000.f);
    FloatP n0 = noise::Noise(x, y, z);
    FloatP n1 = noise::Noise(x + off, y + off, z + off);
    float m0 = 0.f, m1 = 0.f;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            m0 += n0[i];
            m1 += n1[i];
        }
    m0 /= float(PACKET_WIDTH);
    m1 /= float(PACKET_WIDTH);
    float cov = 0.f, v0 = 0.f, v1 = 0.f;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            float d0 = n0[i] - m0, d1 = n1[i] - m1;
            cov += d0 * d1;
            v0 += d0 * d0;
            v1 += d1 * d1;
        }
    float corr = (v0 > 1e-8f && v1 > 1e-8f) ? cov / std::sqrt(v0 * v1) : 0.f;
    Check(std::fabs(corr) < 0.5f,
          "Noise decorrelates across distant lattice cells");
}

// -----------------------------------------------------------------------
// 2. Range bounds.
// -----------------------------------------------------------------------
void
CheckRange()
{
    std::mt19937 rng(0xBEEF);
    // Perlin with the legacy gradient set is bounded well within ~[-1.1,1.1].
    bool noiseOk = true;
    for (int k = 0; k < 64; ++k)
        {
            FloatP x = RandPacket(rng, -200.f, 200.f);
            FloatP y = RandPacket(rng, -200.f, 200.f);
            FloatP z = RandPacket(rng, -200.f, 200.f);
            FloatP n = noise::Noise(x, y, z);
            for (size_t i = 0; i < PACKET_WIDTH; ++i)
                {
                    if (!(n[i] >= -1.2f && n[i] <= 1.2f))
                        noiseOk = false;
                }
        }
    Check(noiseOk, "Noise within [-1.2, 1.2]");

    // FBm / Turbulence bounded by the geometric series sum omega^k.
    const float omega = 0.5f;
    const int oct = 6;
    double bound = 0.0;
    {
        double o = 1.0;
        for (int i = 0; i < oct; ++i)
            {
                bound += o;
                o *= omega;
            }
    }
    bool fbmOk = true, turbOk = true, turbNonNeg = true;
    for (int k = 0; k < 32; ++k)
        {
            Point3fP p(RandPacket(rng, -100.f, 100.f),
                       RandPacket(rng, -100.f, 100.f),
                       RandPacket(rng, -100.f, 100.f));
            FloatP f = noise::FBm(p, omega, oct);
            FloatP t = noise::Turbulence(p, omega, oct);
            for (size_t i = 0; i < PACKET_WIDTH; ++i)
                {
                    if (!(std::fabs(f[i]) <= bound + 1e-3))
                        fbmOk = false;
                    if (!(std::fabs(t[i]) <= bound + 1e-3))
                        turbOk = false;
                    if (!(t[i] >= -1e-6f))
                        turbNonNeg = false;
                }
        }
    Check(fbmOk, "FBm bounded by geometric series");
    Check(turbOk, "Turbulence bounded by geometric series");
    Check(turbNonNeg, "Turbulence >= 0 everywhere");
}

// -----------------------------------------------------------------------
// 3. C1 continuity + zero-at-corner.
// -----------------------------------------------------------------------
void
CheckContinuityAndCorners()
{
    std::mt19937 rng(0x5EED);
    // Continuity: |Noise(p+eps) - Noise(p)| small for eps << 1.
    bool contOk = true;
    const float eps = 1e-4f;
    for (int k = 0; k < 32; ++k)
        {
            FloatP x = RandPacket(rng, -50.f, 50.f);
            FloatP y = RandPacket(rng, -50.f, 50.f);
            FloatP z = RandPacket(rng, -50.f, 50.f);
            FloatP n0 = noise::Noise(x, y, z);
            FloatP n1 = noise::Noise(x + FloatP(eps), y, z);
            for (size_t i = 0; i < PACKET_WIDTH; ++i)
                {
                    // Perlin gradient magnitude is O(1); a 1e-4 step must move
                    // << 1e-2.
                    if (std::fabs(n1[i] - n0[i]) > 1e-2f)
                        contOk = false;
                }
        }
    Check(contOk, "Noise is continuous (small step => small change)");

    // Zero at lattice corners: gradient dot zero-offset == 0.
    bool cornerOk = true;
    for (int k = 0; k < 32; ++k)
        {
            FloatP x = RandPacket(rng, -50.f, 50.f);
            FloatP y = RandPacket(rng, -50.f, 50.f);
            FloatP z = RandPacket(rng, -50.f, 50.f);
            // Snap to integer lattice points.
            FloatP ix = enoki::floor(x), iy = enoki::floor(y),
                   iz = enoki::floor(z);
            FloatP n = noise::Noise(ix, iy, iz);
            for (size_t i = 0; i < PACKET_WIDTH; ++i)
                {
                    if (std::fabs(n[i]) > 1e-5f)
                        cornerOk = false;
                }
        }
    Check(cornerOk, "Noise == 0 at lattice corners");
}

// -----------------------------------------------------------------------
// 5. Scalar x packet match.
// -----------------------------------------------------------------------
void
CheckScalarMatchesPacket()
{
    std::mt19937 rng(0xDA7A);
    FloatP x = RandPacket(rng, -80.f, 80.f);
    FloatP y = RandPacket(rng, -80.f, 80.f);
    FloatP z = RandPacket(rng, -80.f, 80.f);
    FloatP n = noise::Noise(x, y, z);
    bool ok = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            float s = noise::Noise(FloatP(x[i]), FloatP(y[i]), FloatP(z[i]))[0];
            if (std::fabs(s - n[i]) > 1e-5f)
                ok = false;
        }
    Check(ok,
          "Noise scalar-per-lane matches packet (no cross-lane contamination)");

    // Same for FBm.
    Point3fP p(x, y, z);
    FloatP f = noise::FBm(p, 0.5f, 5);
    bool fbmOk = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            Point3fP sp{ FloatP(x[i]), FloatP(y[i]), FloatP(z[i]) };
            float s = noise::FBm(sp, 0.5f, 5)[0];
            if (std::fabs(s - f[i]) > 1e-4f)
                fbmOk = false;
        }
    Check(fbmOk, "FBm scalar-per-lane matches packet");
}

// -----------------------------------------------------------------------
// 6. Inactive-lane garbage safety.
// -----------------------------------------------------------------------
void
CheckInactiveLaneSafety()
{
    std::mt19937 rng(0xABCD);
    FloatP x = RandPacket(rng, -50.f, 50.f);
    FloatP y = RandPacket(rng, -50.f, 50.f);
    FloatP z = RandPacket(rng, -50.f, 50.f);
    FloatP base = noise::Noise(x, y, z);

    // Poison every other lane with huge / NaN coordinates.
    FloatP px = x, py = y, pz = z;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            if (i % 2 == 1)
                {
                    px[i] = std::numeric_limits<float>::quiet_NaN();
                    py[i] = 1e30f;
                    pz[i] = -1e30f;
                }
        }
    FloatP mixed = noise::Noise(px, py, pz);
    bool ok = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            if (i % 2 == 0 && std::fabs(mixed[i] - base[i]) > 1e-6f)
                ok = false;
        }
    Check(ok, "Poisoned lanes do not perturb active lanes");
}

// -----------------------------------------------------------------------
// 7. Octave monotonicity (variance grows with octave count).
// -----------------------------------------------------------------------
void
CheckOctaveMonotonicity()
{
    std::mt19937 rng(0xFEED);
    const int N = 256;
    auto variance = [&](int oct)
        {
            double sum = 0.0, sum2 = 0.0;
            std::mt19937 r(rng); // same seed each call => same sample points
            for (int k = 0; k < N / PACKET_WIDTH; ++k)
                {
                    Point3fP p(RandPacket(r, -30.f, 30.f),
                               RandPacket(r, -30.f, 30.f),
                               RandPacket(r, -30.f, 30.f));
                    FloatP f = noise::FBm(p, 0.5f, oct);
                    for (size_t i = 0; i < PACKET_WIDTH; ++i)
                        {
                            sum += f[i];
                            sum2 += double(f[i]) * f[i];
                        }
                }
            double mean = sum / N;
            return sum2 / N - mean * mean;
        };
    double v1 = variance(1);
    double v4 = variance(4);
    Check(v4 > v1, "FBm variance grows with octave count");
}

// -----------------------------------------------------------------------
// 8. 2D path.
// -----------------------------------------------------------------------
void
Check2D()
{
    std::mt19937 rng(0x2D2D);
    // Continuity.
    bool contOk = true;
    const float eps = 1e-4f;
    for (int k = 0; k < 32; ++k)
        {
            FloatP x = RandPacket(rng, -50.f, 50.f);
            FloatP y = RandPacket(rng, -50.f, 50.f);
            FloatP n0 = noise::Noise(x, y);
            FloatP n1 = noise::Noise(x + FloatP(eps), y);
            for (size_t i = 0; i < PACKET_WIDTH; ++i)
                {
                    if (std::fabs(n1[i] - n0[i]) > 1e-2f)
                        contOk = false;
                }
        }
    Check(contOk, "Noise2D is continuous");

    // Zero at corner.
    bool cornerOk = true;
    for (int k = 0; k < 32; ++k)
        {
            FloatP x = enoki::floor(RandPacket(rng, -50.f, 50.f));
            FloatP y = enoki::floor(RandPacket(rng, -50.f, 50.f));
            FloatP n = noise::Noise(x, y);
            for (size_t i = 0; i < PACKET_WIDTH; ++i)
                {
                    if (std::fabs(n[i]) > 1e-5f)
                        cornerOk = false;
                }
        }
    Check(cornerOk, "Noise2D == 0 at lattice corners");

    // Scalar x packet.
    FloatP x = RandPacket(rng, -80.f, 80.f);
    FloatP y = RandPacket(rng, -80.f, 80.f);
    FloatP n = noise::Noise(x, y);
    bool matchOk = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            float s = noise::Noise(FloatP(x[i]), FloatP(y[i]))[0];
            if (std::fabs(s - n[i]) > 1e-5f)
                matchOk = false;
        }
    Check(matchOk, "Noise2D scalar-per-lane matches packet");
}

} // namespace

int
main()
{
    std::cout << "lux2 noise_check (PACKET_WIDTH=" << PACKET_WIDTH << ")\n";

    CheckDeterminism();
    CheckRange();
    CheckContinuityAndCorners();
    CheckScalarMatchesPacket();
    CheckInactiveLaneSafety();
    CheckOctaveMonotonicity();
    Check2D();

    if (g_failures == 0)
        {
            std::cout << "lux2noisecheck: ALL CHECKS PASSED\n";
            return 0;
        }
    std::cerr << "lux2noisecheck: " << g_failures << " FAILURE(S)\n";
    return 1;
}
