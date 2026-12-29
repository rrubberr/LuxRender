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

// Per-plugin checks for the noise family (fbm, wrinkled, windy, marble,
// cloud) built on core/noise.h. Each plugin is exercised through a Global 3D
// mapping so the mapped point equals the shading position. Covers, per plugin:
//   - determinism across calls
//   - range bounds (geometric series for fbm/wrinkled; [0,1] for windy/cloud)
//   - scalar x packet: every lane equals a per-lane scalar evaluation
//   - inactive-lane garbage safety
// Marble additionally checks the evaluated spectrum is finite/non-negative.

#include "core/texture.h"
#include "core/texture_mapping.h"
#include "core/math/vecp.h"
#include "core/math/transform.h"
#include "textures/fbm.h"
#include "textures/wrinkled.h"
#include "textures/windy.h"
#include "textures/marble.h"
#include "textures/cloud.h"

#include <cmath>
#include <iostream>
#include <limits>
#include <memory>
#include <random>
#include <string>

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

DifferentialGeometryP
MakeDG()
{
    DifferentialGeometryP dg;
    dg.p = Point3fP(FloatP(0.f), FloatP(0.f), FloatP(0.f));
    dg.n = Normal3fP(FloatP(0.f), FloatP(0.f), FloatP(1.f));
    dg.uv_u = FloatP(0.f);
    dg.uv_v = FloatP(0.f);
    dg.dp_du = Vector3fP(FloatP(1.f), FloatP(0.f), FloatP(0.f));
    dg.dp_dv = Vector3fP(FloatP(0.f), FloatP(1.f), FloatP(0.f));
    dg.dp_ds = Vector3fP(FloatP(1.f), FloatP(0.f), FloatP(0.f));
    dg.dp_dt = Vector3fP(FloatP(0.f), FloatP(1.f), FloatP(0.f));
    dg.footprint = FloatP(0.01f);
    return dg;
}

SpectrumWavelengthsP
MakeSW()
{
    SpectrumWavelengthsP sw;
    sw.Sample(FloatP(0.5f));
    return sw;
}

// Fill per-lane positions in [-range, range].
void
SetPositions(DifferentialGeometryP *dg, std::mt19937 &rng, float range)
{
    std::uniform_real_distribution<float> d(-range, range);
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            dg->p.x()[i] = d(rng);
            dg->p.y()[i] = d(rng);
            dg->p.z()[i] = d(rng);
        }
}

// A single-lane DG at a fixed point (for scalar-per-lane reference).
DifferentialGeometryP
DGAt(float x, float y, float z)
{
    DifferentialGeometryP dg = MakeDG();
    dg.p = Point3fP(FloatP(x), FloatP(y), FloatP(z));
    return dg;
}

// Generic float-texture battery.
void
CheckFloatPlugin(const char *name, const FloatTexture &tex, float lo, float hi)
{
    std::mt19937 rng(0x1234);
    DifferentialGeometryP dg = MakeDG();
    SetPositions(&dg, rng, 8.f);

    const SpectrumWavelengthsP sw = MakeSW();
    FloatP a = tex.Evaluate(dg, sw, MaskP(true));
    FloatP b = tex.Evaluate(dg, sw, MaskP(true));

    bool det = true, range = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            if (a[i] != b[i])
                det = false;
            if (!(a[i] >= lo - 1e-3f && a[i] <= hi + 1e-3f))
                range = false;
        }
    Check(det, (std::string(name) + ": deterministic").c_str());
    Check(range, (std::string(name) + ": within expected range").c_str());

    // Scalar x packet.
    bool match = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            DifferentialGeometryP s
                = DGAt(dg.p.x()[i], dg.p.y()[i], dg.p.z()[i]);
            float v = tex.Evaluate(s, sw, MaskP(true))[0];
            if (std::fabs(v - a[i]) > 1e-4f)
                match = false;
        }
    Check(match,
          (std::string(name) + ": scalar-per-lane matches packet").c_str());

    // Inactive-lane garbage safety: poison odd lanes.
    DifferentialGeometryP poisoned = dg;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            if (i % 2 == 1)
                {
                    poisoned.p.x()[i] = std::numeric_limits<float>::quiet_NaN();
                    poisoned.p.y()[i] = 1e30f;
                    poisoned.p.z()[i] = -1e30f;
                }
        }
    FloatP mixed = tex.Evaluate(poisoned, sw, MaskP(true));
    bool safe = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            if (i % 2 == 0 && std::fabs(mixed[i] - a[i]) > 1e-5f)
                safe = false;
        }
    Check(
        safe,
        (std::string(name) + ": poisoned lanes don't perturb active").c_str());
}

void
CheckFbm()
{
    // omega=0.5, octaves=6 => bound sum(0.5^k, k=0..5) = 1.96875
    FBmTexture tex(6, 0.5f, TextureMapping3D::Global(Transform()));
    CheckFloatPlugin("fbm", tex, -1.97f, 1.97f);
}

void
CheckWrinkled()
{
    WrinkledTexture tex(6, 0.5f, TextureMapping3D::Global(Transform()));
    // Turbulence >= 0, bounded by the same geometric series.
    CheckFloatPlugin("wrinkled", tex, 0.f, 1.97f);
}

void
CheckWindy()
{
    WindyTexture tex(TextureMapping3D::Global(Transform()));
    // |FBm(.1P,.5,3)| * FBm(P,.5,6): abs term <= 1.75, wave term in
    // [-1.97,1.97], so the product lies within ~[-3.44,3.44].
    CheckFloatPlugin("windy", tex, -4.f, 4.f);
}

void
CheckMarble()
{
    MarbleTexture tex(6, 0.5f, 1.f, 0.2f,
                      TextureMapping3D::Global(Transform()));
    std::mt19937 rng(0xABCD);
    DifferentialGeometryP dg = MakeDG();
    SetPositions(&dg, rng, 8.f);
    const SpectrumWavelengthsP sw = MakeSW();

    SWCSpectrumP s0 = tex.Evaluate(dg, sw, MaskP(true));
    SWCSpectrumP s1 = tex.Evaluate(dg, sw, MaskP(true));
    bool det = true, finite = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            if (s0[i] != s1[i])
                det = false;
            if (!(std::isfinite(s0[i]) && s0[i] >= -1e-3f))
                finite = false;
        }
    Check(det, "marble: deterministic spectrum");
    Check(finite, "marble: spectrum finite and non-negative");

    // Scalar x packet.
    bool match = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            DifferentialGeometryP s
                = DGAt(dg.p.x()[i], dg.p.y()[i], dg.p.z()[i]);
            float v = tex.Evaluate(s, sw, MaskP(true))[0];
            if (std::fabs(v - s0[i]) > 1e-4f)
                match = false;
        }
    Check(match, "marble: scalar-per-lane matches packet");
}

void
CheckCloud()
{
    // Non-cumulus cloud.
    CloudTexture tex(0.5f, 0.5f, 0.01f, 6.f, 0.9f, 0.8f, 1, 0.75f, 0.f, 0,
                     0.15f, TextureMapping3D::Global(Transform()));
    CheckFloatPlugin("cloud", tex, 0.f, 1.f);

    // Cumulus variant: still [0,1].
    CloudTexture cum(0.5f, 0.5f, 0.01f, 6.f, 0.9f, 0.8f, 1, 0.75f, 0.3f, 8,
                     0.15f, TextureMapping3D::Global(Transform()));
    std::mt19937 rng(0x77);
    DifferentialGeometryP dg = MakeDG();
    SetPositions(&dg, rng, 2.f);
    FloatP v = cum.Evaluate(dg, MakeSW(), MaskP(true));
    bool inRange = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            if (!(v[i] >= -1e-3f && v[i] <= 1.f + 1e-3f))
                inRange = false;
        }
    Check(inRange, "cloud(cumulus): within [0,1]");
}

} // namespace

int
main()
{
    std::cout << "lux2 noise_family_check (PACKET_WIDTH=" << PACKET_WIDTH
              << ")\n";

    CheckFbm();
    CheckWrinkled();
    CheckWindy();
    CheckMarble();
    CheckCloud();

    if (g_failures == 0)
        {
            std::cout << "lux2noisefamilycheck: ALL CHECKS PASSED\n";
            return 0;
        }
    std::cerr << "lux2noisefamilycheck: " << g_failures << " FAILURE(S)\n";
    return 1;
}
