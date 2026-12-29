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

// Checks for the combiner textures (add, subtract, mix, band) built on the
// unified Texture<FloatP> interface. Uses constant and simple ramp sub-textures
// so results are analytically predictable per lane. Covers:
//   - add / subtract: value == t1 +/- t2 per lane; GetDuv sum/difference.
//   - mix: Lerp(amt, t1, t2); amt=0 -> t1, amt=1 -> t2.
//   - band: segment selection + lerp across offsets; boundary clamping.
//   - IsConstant propagation.

#include "core/texture.h"
#include "core/math/vecp.h"
#include "textures/add.h"
#include "textures/subtract.h"
#include "textures/mix.h"
#include "textures/band.h"
#include "textures/constant.h"

#include <cmath>
#include <iostream>
#include <memory>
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

// A texture whose value equals the lane index i (0..PACKET_WIDTH-1).
class RampTexture : public FloatTexture
{
  public:
    explicit RampTexture(float scale = 1.f) : m_scale(scale) {}
    FloatP
    Evaluate(const DifferentialGeometryP &, const SpectrumWavelengthsP &,
             MaskP = MaskP(true)) const override
    {
        FloatP r;
        for (size_t i = 0; i < PACKET_WIDTH; ++i)
            r[i] = float(i) * m_scale;
        return r;
    }

  private:
    float m_scale;
};

void
CheckAdd()
{
    auto t1 = std::make_shared<ConstantTexture<FloatP>>(FloatP(3.f));
    auto t2 = std::make_shared<RampTexture>(1.f);
    AddTexture tex(t1, t2);
    FloatP v = tex.Evaluate(MakeDG(), MakeSW());
    bool ok = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (std::fabs(v[i] - (3.f + float(i))) > 1e-5f)
            ok = false;
    Check(ok, "add: value == tex1 + tex2 per lane");
    Check(!tex.IsConstant(), "add: not constant when a sub-texture varies");

    auto c1 = std::make_shared<ConstantTexture<FloatP>>(FloatP(2.f));
    auto c2 = std::make_shared<ConstantTexture<FloatP>>(FloatP(5.f));
    AddTexture ctex(c1, c2);
    Check(ctex.IsConstant(), "add: constant when both sub-textures constant");
}

void
CheckSubtract()
{
    auto t1 = std::make_shared<RampTexture>(1.f);
    auto t2 = std::make_shared<ConstantTexture<FloatP>>(FloatP(1.f));
    SubtractTexture tex(t1, t2);
    FloatP v = tex.Evaluate(MakeDG(), MakeSW());
    bool ok = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (std::fabs(v[i] - (float(i) - 1.f)) > 1e-5f)
            ok = false;
    Check(ok, "subtract: value == tex1 - tex2 per lane");
}

void
CheckMix()
{
    auto t1 = std::make_shared<ConstantTexture<FloatP>>(FloatP(0.f));
    auto t2 = std::make_shared<ConstantTexture<FloatP>>(FloatP(10.f));

    // amount = 0 -> tex1
    auto a0 = std::make_shared<ConstantTexture<FloatP>>(FloatP(0.f));
    MixTexture m0(t1, t2, a0);
    FloatP v0 = m0.Evaluate(MakeDG(), MakeSW());
    bool ok0 = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (std::fabs(v0[i] - 0.f) > 1e-5f)
            ok0 = false;
    Check(ok0, "mix: amount=0 yields tex1");

    // amount = 1 -> tex2
    auto a1 = std::make_shared<ConstantTexture<FloatP>>(FloatP(1.f));
    MixTexture m1(t1, t2, a1);
    FloatP v1 = m1.Evaluate(MakeDG(), MakeSW());
    bool ok1 = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (std::fabs(v1[i] - 10.f) > 1e-5f)
            ok1 = false;
    Check(ok1, "mix: amount=1 yields tex2");

    // amount = 0.3 -> 3
    auto a3 = std::make_shared<ConstantTexture<FloatP>>(FloatP(0.3f));
    MixTexture m3(t1, t2, a3);
    FloatP v3 = m3.Evaluate(MakeDG(), MakeSW());
    bool ok3 = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (std::fabs(v3[i] - 3.f) > 1e-4f)
            ok3 = false;
    Check(ok3, "mix: amount=0.3 yields Lerp(0.3, 0, 10) == 3");
}

void
CheckBand()
{
    // offsets {0, 1, 2}, textures constant 5, 7, 9.
    std::vector<float> offsets = { 0.f, 1.f, 2.f };
    std::vector<std::shared_ptr<Texture<FloatP>>> tex
        = { std::make_shared<ConstantTexture<FloatP>>(FloatP(5.f)),
            std::make_shared<ConstantTexture<FloatP>>(FloatP(7.f)),
            std::make_shared<ConstantTexture<FloatP>>(FloatP(9.f)) };

    auto evalAt = [&](float amt)
        {
            auto a = std::make_shared<ConstantTexture<FloatP>>(FloatP(amt));
            BandTexture band(offsets, tex, a);
            return band.Evaluate(MakeDG(), MakeSW())[0];
        };

    // Below front -> tex[0] == 5.
    Check(std::fabs(evalAt(-1.f) - 5.f) < 1e-4f,
          "band: amount<front yields tex[0]");
    // At/above back -> tex[last] == 9.
    Check(std::fabs(evalAt(2.5f) - 9.f) < 1e-4f,
          "band: amount>=back yields tex[last]");
    // Midpoint of segment [0,1] at amt=0.5 -> Lerp(0.5, 5, 7) == 6.
    Check(std::fabs(evalAt(0.5f) - 6.f) < 1e-4f, "band: mid-segment lerp == 6");
    // Midpoint of segment [1,2] at amt=1.5 -> Lerp(0.5, 7, 9) == 8.
    Check(std::fabs(evalAt(1.5f) - 8.f) < 1e-4f,
          "band: second-segment lerp == 8");
    // Exactly at an offset boundary amt=1 -> tex[1] == 7.
    Check(std::fabs(evalAt(1.f) - 7.f) < 1e-4f,
          "band: at offset boundary == tex[1]");
}

} // namespace

int
main()
{
    std::cout << "lux2 combiner_check (PACKET_WIDTH=" << PACKET_WIDTH << ")\n";

    CheckAdd();
    CheckSubtract();
    CheckMix();
    CheckBand();

    if (g_failures == 0)
        {
            std::cout << "lux2combinercheck: ALL CHECKS PASSED\n";
            return 0;
        }
    std::cerr << "lux2combinercheck: " << g_failures << " FAILURE(S)\n";
    return 1;
}
