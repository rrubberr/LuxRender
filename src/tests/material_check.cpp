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
// Tests are machine generated. Proceed with caution!

// Verifies the D.1 matte material (Lambertian + Oren--Nayar).
//
//   1. flags() == DiffuseReflection | FrontSide.
//   2. SampleF yields a hemisphere direction, pdf >= 0, finite f,
//      sampledType == DiffuseReflection, specular == false.
//   3. Pdf matches cos(theta) * INVPI on the front side, 0 on the back.
//   4. At sigma == 0 the lobe equals kd/pi (Lambertian, cos pulled out).
//   5. At sigma > 0 the lobe deviates from kd/pi (Oren--Nayar active).

#include "core/bsdf.h"
#include "core/bsdf_type.h"
#include "core/color/spectrum.h"
#include "core/texture.h"
#include "core/math/vecp.h"
#include "core/math/math.h"
#include "core/fresnel.h"
#include "materials/matte.h"
#include "materials/metal2.h"
#include "materials/glass.h"
#include "materials/carpaint.h"
#include "materials/cloth.h"
#include "materials/scatter.h"
#include "core/phase.h"
#include "textures/constant.h"
#include "textures/fresnelcolor.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <memory>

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

template <typename P>
auto
lane(const P &v, size_t i)
{
    return v[i];
}

DifferentialGeometryP
MakeDG()
{
    DifferentialGeometryP dg;
    dg.p = Point3fP(FloatP(0.f), FloatP(0.f), FloatP(0.f));
    dg.n = Normal3fP(FloatP(0.f), FloatP(0.f), FloatP(1.f));
    // sideTest() reads ng; a zero ng kills every lane (st == 0).
    dg.ng = Normal3fP(FloatP(0.f), FloatP(0.f), FloatP(1.f));
    dg.uv_u = FloatP(0.f);
    dg.uv_v = FloatP(0.f);
    dg.dp_du = Vector3fP(FloatP(1.f), FloatP(0.f), FloatP(0.f));
    dg.dp_dv = Vector3fP(FloatP(0.f), FloatP(1.f), FloatP(0.f));
    dg.dp_ds = Vector3fP(FloatP(1.f), FloatP(0.f), FloatP(0.f));
    dg.dp_dt = Vector3fP(FloatP(0.f), FloatP(1.f), FloatP(0.f));
    return dg;
}

SpectrumWavelengthsP
MakeSW()
{
    SpectrumWavelengthsP sw;
    sw.Sample(FloatP(0.5f));
    return sw;
}

std::shared_ptr<MatteMaterial>
MakeMatte(float sigmaDeg)
{
    auto kd = std::make_shared<ConstantColorTexture>(
        RGBColorP(FloatP(0.8f), FloatP(0.8f), FloatP(0.8f)));
    auto sigma = std::make_shared<ConstantFloatTexture>(FloatP(sigmaDeg));
    return std::make_shared<MatteMaterial>(kd, sigma);
}

// wo on the +n hemisphere (lux2 convention: wo = -incidentDir, face-forward).
// Reflection requires wi on the same hemisphere as wo (sameHemisphere and
// sideTest both key off it), so every reflection case uses this.
Vector3fP
MakeWoRefl()
{
    Vector3fP wo(FloatP(0.3f), FloatP(-0.2f), FloatP(1.f));
    return enoki::normalize(wo);
}

void
CheckFlags()
{
    auto m = MakeMatte(0.f);
    // Legacy matte is two-sided: FrontSide | BackSide.
    const uint32_t expected = uint32_t(BSDFType::DiffuseReflection)
                              | uint32_t(BSDFType::FrontSide)
                              | uint32_t(BSDFType::BackSide);
    Check(m->flags() == expected,
          "matte flags == DiffuseReflection | Front | Back");
}

void
CheckSample()
{
    auto m = MakeMatte(0.f);
    const DifferentialGeometryP dg = MakeDG();
    const SpectrumWavelengthsP sw = MakeSW();
    const Vector3fP wo = MakeWoRefl();

    BSDFSampleP s;
    s.pdf = FloatP(-999.f);
    m->SampleF(sw, wo, dg, FloatP(0.37f), FloatP(0.61f), FloatP(0.5f), &s,
               TransportMode::Radiance, uint32_t(BSDFType::All), MaskP(true));

    bool pdfOk = true, fFinite = true, hemiOk = true, typeOk = true,
         specOk = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            if (!(lane(s.pdf, i) >= 0.f))
                pdfOk = false;
            float x = lane(s.f, i);
            if (!(x >= 0.f) || !(x < 1e30f))
                fFinite = false;
            float dn = lane(s.wi, 2)[i]; // z component (n == +Z)
            if (!(dn > 0.f))
                hemiOk = false;
            if (lane(s.sampledType, i) != uint32_t(BSDFType::DiffuseReflection))
                typeOk = false;
            if (lane(s.specular, i))
                specOk = false;
        }
    Check(pdfOk, "SampleF pdf >= 0 on every lane");
    Check(fFinite, "SampleF f finite and non-negative");
    Check(hemiOk, "SampleF wi on the +n hemisphere");
    Check(typeOk, "SampleF sampledType == DiffuseReflection");
    Check(specOk, "SampleF specular == false");
}

void
CheckPdf()
{
    auto m = MakeMatte(0.f);
    const DifferentialGeometryP dg = MakeDG();
    const SpectrumWavelengthsP sw = MakeSW();
    const Vector3fP wo = MakeWoRefl();

    // Front-side direction: expect cos(theta) * INVPI.
    Vector3fP wiF
        = enoki::normalize(Vector3fP(FloatP(0.2f), FloatP(0.1f), FloatP(0.9f)));
    FloatP pdfF = m->Pdf(sw, wiF, wo, dg, uint32_t(BSDFType::All),
                         TransportMode::Radiance, MaskP(true));
    float cosT = 0.9f / std::sqrt(0.2f * 0.2f + 0.1f * 0.1f + 0.9f * 0.9f);
    float expect = cosT * INVPI;
    bool frontOk = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (std::fabs(lane(pdfF, i) - expect) > 1e-4f)
            frontOk = false;
    Check(frontOk, "Pdf == cos(theta)*INVPI on the front side");

    // Back-side direction: expect 0.
    Vector3fP wiB = enoki::normalize(
        Vector3fP(FloatP(0.2f), FloatP(0.1f), FloatP(-0.9f)));
    FloatP pdfB = m->Pdf(sw, wiB, wo, dg, uint32_t(BSDFType::All),
                         TransportMode::Radiance, MaskP(true));
    bool backOk = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (std::fabs(lane(pdfB, i)) > 1e-6f)
            backOk = false;
    Check(backOk, "Pdf == 0 on the back side");
}

// Mean per-lane difference between the sampled folded multiplier and kd.
// Under the new BSDFSampleP contract f is the multiplier the integrator
// applies directly (T *= f): the cosine/pdf factors cancel, so at
// sigma == 0 f equals kd, not kd/pi.
float
MeanLobeRatio(const MatteMaterial &m)
{
    const DifferentialGeometryP dg = MakeDG();
    const SpectrumWavelengthsP sw = MakeSW();
    const Vector3fP wo = MakeWoRefl();

    BSDFSampleP s;
    m.SampleF(sw, wo, dg, FloatP(0.37f), FloatP(0.61f), FloatP(0.5f), &s,
              TransportMode::Radiance, uint32_t(BSDFType::All), MaskP(true));

    // kd for the constant color at this SW.
    ConstantColorTexture kd(
        RGBColorP(FloatP(0.8f), FloatP(0.8f), FloatP(0.8f)));
    SWCSpectrumP kdS = kd.Evaluate(dg, sw, MaskP(true));

    float sum = 0.f;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            float lobe = lane(s.f, i);
            float ref = lane(kdS, i);
            sum += (lobe - ref);
        }
    return sum / float(PACKET_WIDTH);
}

void
CheckLambertian()
{
    auto m = MakeMatte(0.f);
    float diff = MeanLobeRatio(*m);
    Check(std::fabs(diff) < 1e-4f, "sigma==0 folded f equals kd (Lambertian)");
}

void
CheckOrenNayar()
{
    auto m = MakeMatte(35.f);
    float diff = MeanLobeRatio(*m);
    // At sigma>0 the Oren--Nayar lobe must differ from the Lambertian kd.
    Check(std::fabs(diff) > 1e-3f,
          "sigma>0 f deviates from kd (Oren--Nayar active)");
}

// -----------------------------------------------------------------------
// D.2 metal2 (Schlick microfacet + FULL FresnelGeneral).
// -----------------------------------------------------------------------
std::shared_ptr<Metal2Material>
MakeMetal2(float rough)
{
    auto kr = std::make_shared<ConstantColorTexture>(
        RGBColorP(FloatP(0.7f), FloatP(0.7f), FloatP(0.7f)));
    auto fr = std::make_shared<FresnelColorTexture>(kr);
    auto nu = std::make_shared<ConstantFloatTexture>(FloatP(rough));
    auto nv = std::make_shared<ConstantFloatTexture>(FloatP(rough));
    return std::make_shared<Metal2Material>(fr, nu, nv);
}

void
CheckMetal2Flags()
{
    auto m = MakeMetal2(0.01f);
    // Legacy metal2 is two-sided: FrontSide | BackSide.
    const uint32_t expected = uint32_t(BSDFType::GlossyReflection)
                              | uint32_t(BSDFType::FrontSide)
                              | uint32_t(BSDFType::BackSide);
    Check(m->flags() == expected,
          "metal2 flags == GlossyReflection | Front | Back");
}

void
CheckMetal2Sample()
{
    auto m = MakeMetal2(0.01f);
    const DifferentialGeometryP dg = MakeDG();
    const SpectrumWavelengthsP sw = MakeSW();
    const Vector3fP wo = MakeWoRefl();

    BSDFSampleP s;
    s.pdf = FloatP(-999.f);
    m->SampleF(sw, wo, dg, FloatP(0.31f), FloatP(0.72f), FloatP(0.5f), &s,
               TransportMode::Radiance, uint32_t(BSDFType::All), MaskP(true));

    bool pdfPos = true, fFinite = true, typeOk = true, specOk = true,
         hemiOk = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            if (!(lane(s.pdf, i) > 0.f))
                pdfPos = false;
            float x = lane(s.f, i);
            if (!(x >= 0.f) || !(x < 1e30f))
                fFinite = false;
            if (!(lane(s.wi, 2)[i] > 0.f))
                hemiOk = false;
            if (lane(s.sampledType, i) != uint32_t(BSDFType::GlossyReflection))
                typeOk = false;
            if (lane(s.specular, i))
                specOk = false;
        }
    Check(pdfPos, "metal2 SampleF pdf > 0 on every lane");
    Check(fFinite, "metal2 SampleF f finite and non-negative");
    Check(hemiOk, "metal2 SampleF wi on the +n hemisphere");
    Check(typeOk, "metal2 SampleF sampledType == GlossyReflection");
    Check(specOk, "metal2 SampleF specular == false");
}

// Pdf(wo, wi) must reproduce the pdf SampleF returned (both D(wh)/(4|cosTH|)).
void
CheckMetal2PdfConsistency()
{
    auto m = MakeMetal2(0.01f);
    const DifferentialGeometryP dg = MakeDG();
    const SpectrumWavelengthsP sw = MakeSW();
    const Vector3fP wo = MakeWoRefl();

    BSDFSampleP s;
    m->SampleF(sw, wo, dg, FloatP(0.31f), FloatP(0.72f), FloatP(0.5f), &s,
               TransportMode::Radiance, uint32_t(BSDFType::All), MaskP(true));

    FloatP pdfEval = m->Pdf(sw, s.wi, wo, dg, uint32_t(BSDFType::All),
                            TransportMode::Radiance, MaskP(true));

    bool ok = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            float a = lane(s.pdf, i), b = lane(pdfEval, i);
            if (!(b > 0.f))
                ok = false;
            if (std::fabs(a - b) > 1e-3f * std::max(1.f, std::fabs(a)))
                ok = false;
        }
    Check(ok, "metal2 Pdf(wo,wi) matches SampleF pdf (D(wh)/4|cosTH|)");
}

// At normal incidence the FULL model must reduce to FrCond (plan §2.4).
void
CheckMetal2FresnelNormal()
{
    const SWCSpectrumP c(FloatP(0.7f));
    FresnelGeneralP fg;
    fg.eta = FresnelApproxEta(c);
    fg.k = FresnelApproxK(c);
    fg.model = FresnelModel::Full;

    SWCSpectrumP full = FresnelGeneralEvaluate(fg, FloatP(1.f));
    SWCSpectrumP cond = FrCond(FloatP(1.f), fg.eta, fg.k);

    bool ok = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            float a = lane(full, i), b = lane(cond, i);
            if (std::fabs(a - b) > 1e-3f * std::max(1.f, std::fabs(b)))
                ok = false;
        }
    Check(ok, "metal2 FULL Fresnel == FrCond at normal incidence");
}

// -----------------------------------------------------------------------
// D.3 glass (specular dielectric, Fresnel-importance-sampled lobes).
// -----------------------------------------------------------------------
std::shared_ptr<GlassMaterial>
MakeGlass(float index)
{
    auto kr = std::make_shared<ConstantColorTexture>(
        RGBColorP(FloatP(0.8f), FloatP(0.8f), FloatP(0.8f)));
    auto kt = std::make_shared<ConstantColorTexture>(
        RGBColorP(FloatP(0.8f), FloatP(0.8f), FloatP(0.8f)));
    auto idx = std::make_shared<ConstantFloatTexture>(FloatP(index));
    auto cauchyb = std::make_shared<ConstantFloatTexture>(FloatP(0.f));
    auto film = std::make_shared<ConstantFloatTexture>(FloatP(0.f));
    auto filmindex = std::make_shared<ConstantFloatTexture>(FloatP(1.5f));
    return std::make_shared<GlassMaterial>(kr, kt, idx, cauchyb, film,
                                           filmindex, false);
}

void
CheckGlassFlags()
{
    auto m = MakeGlass(1.5f);
    const uint32_t expected = uint32_t(BSDFType::SpecularReflection)
                              | uint32_t(BSDFType::SpecularTransmission)
                              | uint32_t(BSDFType::FrontSide)
                              | uint32_t(BSDFType::BackSide);
    Check(m->flags() == expected,
          "glass flags == SpecRefl | SpecTrans | Front | Back");
}

// Force a lobe with the coin (u2): u2=0 -> reflect (F>0), u2=1 -> transmit
// (F<1).
void
CheckGlassNormal()
{
    auto m = MakeGlass(1.5f);
    const DifferentialGeometryP dg = MakeDG();
    const SpectrumWavelengthsP sw = MakeSW();
    // Entering: wo on the +n side.
    const Vector3fP wo
        = enoki::normalize(Vector3fP(FloatP(0.1f), FloatP(0.f), FloatP(1.f)));

    // Reflect (u2 = 0): pdf == F ~= ((1.5-1)/(1.5+1))^2 = 0.04.
    BSDFSampleP sr;
    m->SampleF(sw, wo, dg, FloatP(0.f), FloatP(0.f), FloatP(0.f), &sr,
               TransportMode::Radiance, uint32_t(BSDFType::All), MaskP(true));
    bool reflType = true, reflPdf = true, reflSpec = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            if (lane(sr.sampledType, i)
                != uint32_t(BSDFType::SpecularReflection))
                reflType = false;
            if (std::fabs(lane(sr.pdf, i) - 0.04f) > 1e-3f)
                reflPdf = false;
            if (!lane(sr.specular, i))
                reflSpec = false;
        }
    Check(reflType, "glass normal u2=0 -> SpecularReflection");
    Check(reflPdf, "glass normal reflect pdf == F ~= 0.04");
    Check(reflSpec, "glass specular == true");

    // Transmit (u2 = 1): pdf == 1 - F ~= 0.96.
    BSDFSampleP st;
    m->SampleF(sw, wo, dg, FloatP(0.f), FloatP(0.f), FloatP(1.f), &st,
               TransportMode::Radiance, uint32_t(BSDFType::All), MaskP(true));
    bool transType = true, transPdf = true, transFinite = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            if (lane(st.sampledType, i)
                != uint32_t(BSDFType::SpecularTransmission))
                transType = false;
            if (std::fabs(lane(st.pdf, i) - 0.96f) > 1e-3f)
                transPdf = false;
            float x = lane(st.f, i);
            if (!(x >= 0.f) || !(x < 1e30f))
                transFinite = false;
        }
    Check(transType, "glass normal u2=1 -> SpecularTransmission");
    Check(transPdf, "glass normal transmit pdf == 1-F ~= 0.96");
    Check(transFinite, "glass transmit f finite and non-negative");
}

// Grazing incidence: F -> 1, so the reflect coin (u2 < F) fires for u2 near 1.
void
CheckGlassGrazing()
{
    auto m = MakeGlass(1.5f);
    const DifferentialGeometryP dg = MakeDG();
    const SpectrumWavelengthsP sw = MakeSW();
    // Entering, very grazing (wo.z small positive).
    const Vector3fP wo
        = enoki::normalize(Vector3fP(FloatP(1.f), FloatP(0.f), FloatP(0.02f)));

    // Force the reflect branch (u2 = 0) and check its pdf (= F) is high,
    // demonstrating F -> 1 at grazing incidence.
    BSDFSampleP s;
    m->SampleF(sw, wo, dg, FloatP(0.f), FloatP(0.f), FloatP(0.f), &s,
               TransportMode::Radiance, uint32_t(BSDFType::All), MaskP(true));
    bool ok = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (!(lane(s.pdf, i) > 0.85f))
            ok = false;
    Check(ok, "glass grazing -> reflect pdf (F) high (F -> 1)");
}

// Total internal reflection: ray inside (wo on -n side) beyond the critical
// angle -> F == 1, forced reflect regardless of coin.
void
CheckGlassTIR()
{
    auto m = MakeGlass(1.5f);
    const DifferentialGeometryP dg = MakeDG();
    const SpectrumWavelengthsP sw = MakeSW();
    // Not entering (wo.z < 0), grazing enough that eta^2 * sin^2 >= 1.
    const Vector3fP wo
        = enoki::normalize(Vector3fP(FloatP(0.9f), FloatP(0.f), FloatP(-0.4f)));

    BSDFSampleP s;
    m->SampleF(sw, wo, dg, FloatP(0.f), FloatP(0.f), FloatP(0.5f), &s,
               TransportMode::Radiance, uint32_t(BSDFType::All), MaskP(true));
    bool typeOk = true, pdfOk = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            if (lane(s.sampledType, i)
                != uint32_t(BSDFType::SpecularReflection))
                typeOk = false;
            if (std::fabs(lane(s.pdf, i) - 1.f) > 1e-3f)
                pdfOk = false;
        }
    Check(typeOk, "glass TIR -> SpecularReflection");
    Check(pdfOk, "glass TIR pdf == 1 (F == 1)");
}

// typeMask lobe restriction (irradiance-cache prerequisite).
void
CheckMatteMaskReject()
{
    auto m = MakeMatte(0.f);
    const DifferentialGeometryP dg = MakeDG();
    const SpectrumWavelengthsP sw = MakeSW();
    const Vector3fP wo = MakeWoRefl();

    // Mask without DiffuseReflection: every lane rejected (pdf == 0).
    BSDFSampleP s;
    s.pdf = FloatP(-999.f);
    m->SampleF(sw, wo, dg, FloatP(0.37f), FloatP(0.61f), FloatP(0.5f), &s,
               TransportMode::Radiance, uint32_t(BSDFType::GlossyReflection),
               MaskP(true));
    bool rejected = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (!(lane(s.pdf, i) == 0.f))
            rejected = false;
    Check(rejected, "matte SampleF: mask without DiffuseReflection -> pdf 0");
}

void
CheckGlassMaskSelect()
{
    auto m = MakeGlass(1.5f);
    const DifferentialGeometryP dg = MakeDG();
    const SpectrumWavelengthsP sw = MakeSW();
    const Vector3fP wo
        = enoki::normalize(Vector3fP(FloatP(0.1f), FloatP(0.f), FloatP(1.f)));

    // Reflection-only mask with the transmit coin (u2=1): must still
    // reflect, because transmission was dropped from the mixture.
    BSDFSampleP s;
    m->SampleF(sw, wo, dg, FloatP(0.f), FloatP(0.f), FloatP(1.f), &s,
               TransportMode::Radiance, uint32_t(BSDFType::SpecularReflection),
               MaskP(true));
    bool reflOnly = true, pdfOk = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            if (lane(s.sampledType, i)
                != uint32_t(BSDFType::SpecularReflection))
                reflOnly = false;
            // Renormalized mixture: pdf == wR/total == 1.
            if (std::fabs(lane(s.pdf, i) - 1.f) > 1e-3f)
                pdfOk = false;
        }
    Check(reflOnly, "glass mask=SpecRefl: coin=1 still reflects");
    Check(pdfOk, "glass mask=SpecRefl: renormalized pdf == 1");

    // Empty intersection: pdf == 0 on every lane.
    BSDFSampleP s2;
    m->SampleF(sw, wo, dg, FloatP(0.f), FloatP(0.f), FloatP(0.5f), &s2,
               TransportMode::Radiance, uint32_t(BSDFType::Diffuse),
               MaskP(true));
    bool rejected = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (!(lane(s2.pdf, i) == 0.f))
            rejected = false;
    Check(rejected, "glass mask=Diffuse (empty): pdf 0");
}

// -----------------------------------------------------------------------
// D.4 carpaint (three Schlick clear-coat layers over an absorbing base).
//
// The MultiBSDF mixture correction guarantees SampleF's reported pdf equals
// the standalone Pdf() at the sampled pair, and that f * pdf reproduces the
// folded Eval().f in Radiance mode. These hold for any lobe mix, so they are
// the load-bearing regression checks for the ported material.
// -----------------------------------------------------------------------
std::shared_ptr<CarPaintMaterial>
MakeCarPaint(bool singleCoat)
{
    auto kd = std::make_shared<ConstantColorTexture>(
        RGBColorP(FloatP(0.5f), FloatP(0.1f), FloatP(0.1f)));
    auto ka = std::make_shared<ConstantColorTexture>(
        RGBColorP(FloatP(0.f), FloatP(0.f), FloatP(0.f)));
    auto depth = std::make_shared<ConstantFloatTexture>(FloatP(0.f));
    // A nonzero Ks_i with M_i > 0 makes layer i present. singleCoat keeps only
    // the third layer (mirrors the "2k acrylack" preset where Ks1 == 0).
    const float on = singleCoat ? 0.f : 1.f;
    auto ks1 = std::make_shared<ConstantColorTexture>(
        RGBColorP(FloatP(0.01f * on), FloatP(0.01f * on), FloatP(0.01f * on)));
    auto ks2 = std::make_shared<ConstantColorTexture>(
        RGBColorP(FloatP(0.02f * on), FloatP(0.02f * on), FloatP(0.02f * on)));
    auto ks3 = std::make_shared<ConstantColorTexture>(
        RGBColorP(FloatP(0.01f), FloatP(0.01f), FloatP(0.01f)));
    auto r1 = std::make_shared<ConstantFloatTexture>(FloatP(0.15f));
    auto r2 = std::make_shared<ConstantFloatTexture>(FloatP(0.09f));
    auto r3 = std::make_shared<ConstantFloatTexture>(FloatP(0.9f));
    auto m1 = std::make_shared<ConstantFloatTexture>(FloatP(0.32f));
    auto m2 = std::make_shared<ConstantFloatTexture>(FloatP(0.11f));
    auto m3 = std::make_shared<ConstantFloatTexture>(FloatP(0.013f));
    return std::make_shared<CarPaintMaterial>(kd, ka, depth, ks1, ks2, ks3, r1,
                                              r2, r3, m1, m2, m3);
}

void
CheckCarPaintFlags()
{
    auto m = MakeCarPaint(false);
    const uint32_t expected = uint32_t(BSDFType::GlossyReflection)
                              | uint32_t(BSDFType::FrontSide)
                              | uint32_t(BSDFType::BackSide);
    Check(m->flags() == expected,
          "carpaint flags == GlossyReflection | Front | Back");
}

// SampleF pdf must equal Pdf() at the sampled pair; f * pdf must equal
// Eval().f in Radiance mode. Checked for a full three-coat mix and a single
// coat (the latter exercises the absent-lobe selection path).
void
CheckCarPaintConsistency(bool singleCoat)
{
    auto m = MakeCarPaint(singleCoat);
    const DifferentialGeometryP dg = MakeDG();
    const SpectrumWavelengthsP sw = MakeSW();
    const Vector3fP wo = MakeWoRefl();

    // A few sample points so different u3 values select the coat layers and
    // the absorbing base, and different u0 hit the base diffuse/specular
    // branches. Accepted lanes must satisfy the mixture identities; a point
    // may legitimately reject every lane (see below), so acceptance is
    // aggregated across all points rather than required per point.
    const float us[][3] = { { 0.37f, 0.61f, 0.10f },
                            { 0.20f, 0.45f, 0.50f },
                            { 0.80f, 0.30f, 0.90f } };

    bool pdfOk = true, fOk = true, anyAccepted = false;
    for (TransportMode mode :
         { TransportMode::Radiance, TransportMode::Importance })
        {
            for (const auto &u : us)
                {
                    BSDFSampleP s;
                    m->SampleF(sw, wo, dg, FloatP(u[0]), FloatP(u[1]),
                               FloatP(u[2]), &s, mode, uint32_t(BSDFType::All),
                               MaskP(true));

                    FloatP pdfEval
                        = m->Pdf(sw, s.wi, wo, dg, uint32_t(BSDFType::All),
                                 mode, MaskP(true));
                    // SampleF legitimately rejects a lane (pdf == 0) when the
                    // picked lobe's own sampler fails -- e.g. the base
                    // half-vector branch yields a wi on the wrong hemisphere,
                    // exactly as legacy SchlickBRDF::SampleF returns false on
                    // !SameHemisphere. The integrator resamples those; only
                    // accepted lanes must satisfy the mixture identities.
                    for (size_t i = 0; i < PACKET_WIDTH; ++i)
                        {
                            float a = lane(s.pdf, i);
                            if (!(a > 0.f))
                                continue; // rejected lane: nothing to compare
                            anyAccepted = true;
                            float b = lane(pdfEval, i);
                            if (std::fabs(a - b) > 1e-3f * std::fabs(b) + 1e-6f)
                                {
                                    std::cerr << "    [pdf] u=(" << u[0] << ','
                                              << u[1] << ',' << u[2]
                                              << ") lane=" << i << " a=" << a
                                              << " b=" << b << std::endl;
                                    pdfOk = false;
                                }
                        }

                    // f * pdf reproduces the folded Eval().f only in Radiance
                    // mode (Importance applies an extra ng Jacobian to both
                    // sides).
                    if (mode == TransportMode::Radiance)
                        {
                            BSDFEvalP ev;
                            m->Eval(sw, s.wi, wo, dg, TransportMode::Radiance,
                                    &ev, uint32_t(BSDFType::All), MaskP(true));
                            for (size_t i = 0; i < PACKET_WIDTH; ++i)
                                {
                                    if (!(lane(s.pdf, i) > 0.f))
                                        continue; // rejected lane
                                    float a = lane(s.f, i) * lane(s.pdf, i);
                                    float b = lane(ev.f, i);
                                    if (std::fabs(a - b)
                                        > 1e-3f * std::fabs(b) + 1e-6f)
                                        {
                                            std::cerr
                                                << "    [f] u=(" << u[0] << ','
                                                << u[1] << ',' << u[2]
                                                << ") lane=" << i << " a=" << a
                                                << " b=" << b << std::endl;
                                            fOk = false;
                                        }
                                }
                        }
                }
        }
    Check(pdfOk, "carpaint SampleF pdf == Pdf()");
    Check(fOk, "carpaint f * pdf == Eval().f (Radiance)");
    Check(anyAccepted, "carpaint SampleF accepts at least one lane");
}

// A typeMask without GlossyReflection must reject every lane in SampleF and
// zero both Pdf() and Eval(), matching legacy where all lobes are GLOSSY.
void
CheckCarPaintMaskReject()
{
    auto m = MakeCarPaint(false);
    const DifferentialGeometryP dg = MakeDG();
    const SpectrumWavelengthsP sw = MakeSW();
    const Vector3fP wo = MakeWoRefl();
    const uint32_t noGlossy = ~uint32_t(BSDFType::GlossyReflection);

    BSDFSampleP s;
    m->SampleF(sw, wo, dg, FloatP(0.37f), FloatP(0.61f), FloatP(0.44f), &s,
               TransportMode::Radiance, noGlossy, MaskP(true));
    bool pdfZero = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (!(lane(s.pdf, i) == 0.f))
            pdfZero = false;
    Check(pdfZero, "carpaint SampleF rejects without GlossyReflection");

    FloatP pdfEval = m->Pdf(sw, wo, wo, dg, noGlossy, TransportMode::Radiance,
                            MaskP(true));
    bool pdfEvalZero = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (!(lane(pdfEval, i) == 0.f))
            pdfEvalZero = false;
    Check(pdfEvalZero, "carpaint Pdf() is zero without GlossyReflection");
}

// -----------------------------------------------------------------------
// Cloth (Irawan & Marschner woven BRDF).
//
// A minimal single-yarn weave keeps the construction-time specular
// normalization estimate cheap while exercising the full SampleF/Eval/Pdf
// path. Both lobes (Lambertian + Irawan) share BxDF::Pdf, so the SampleF pdf
// must equal Pdf() exactly on accepted lanes, and f * pdf must reproduce
// Eval().f in Radiance mode (the Irawan integrand is symmetric in om_i/om_r).
// -----------------------------------------------------------------------
std::shared_ptr<ClothMaterial>
MakeCloth()
{
    ClothMaterial::WeaveData w;
    w.alpha = 0.01f;
    w.beta = 4.0f;
    w.ss = 0.0f;
    w.hWidth = 0.5f;
    w.warpArea = 5.0f;
    w.weftArea = 1.0f;
    w.tileWidth = 1;
    w.tileHeight = 1;
    w.fineness = 0.0f;
    w.period = 0.0f;
    w.repeatU = 1.0f;
    w.repeatV = 1.0f;
    w.pattern = { 1 };
    // A single warp filament yarn (psi == 0).
    w.yarns = { { 0.0f, 12.0f * 0.017453292519943295f, 0.0f, 1.0f, 5.0f, 0.5f,
                  0.5f, true } };

    auto c = [](float v)
        {
            return std::make_shared<ConstantColorTexture>(
                RGBColorP(FloatP(v), FloatP(v), FloatP(v)));
        };
    return std::make_shared<ClothMaterial>(c(0.5f), c(0.02f), c(0.5f), c(0.02f),
                                           std::move(w));
}

void
CheckClothFlags()
{
    auto m = MakeCloth();
    const uint32_t expected = uint32_t(BSDFType::DiffuseReflection)
                              | uint32_t(BSDFType::GlossyReflection)
                              | uint32_t(BSDFType::FrontSide)
                              | uint32_t(BSDFType::BackSide);
    Check(m->flags() == expected,
          "cloth flags == Diffuse | Glossy | Front | Back");
}

void
CheckClothSample()
{
    auto m = MakeCloth();
    const DifferentialGeometryP dg = MakeDG();
    const SpectrumWavelengthsP sw = MakeSW();
    const Vector3fP wo = MakeWoRefl();

    bool pdfOk = true, fFinite = true, typeOk = true, specOk = true,
         anyAccepted = false;
    for (const float u2 : { 0.25f, 0.75f })
        {
            BSDFSampleP s;
            s.pdf = FloatP(-999.f);
            m->SampleF(sw, wo, dg, FloatP(0.37f), FloatP(0.61f), FloatP(u2), &s,
                       TransportMode::Radiance, uint32_t(BSDFType::All),
                       MaskP(true));
            for (size_t i = 0; i < PACKET_WIDTH; ++i)
                {
                    if (!(lane(s.pdf, i) >= 0.f))
                        pdfOk = false;
                    float x = lane(s.f, i);
                    if (!(x == x && x < 1e30f))
                        fFinite = false; // NaN / huge
                    uint32_t t = lane(s.sampledType, i);
                    if (!(t == uint32_t(BSDFType::DiffuseReflection)
                          || t == uint32_t(BSDFType::GlossyReflection)))
                        typeOk = false;
                    if (lane(s.specular, i))
                        specOk = false;
                    if (lane(s.pdf, i) > 0.f)
                        anyAccepted = true;
                }
        }
    Check(pdfOk, "cloth SampleF pdf >= 0");
    Check(fFinite, "cloth SampleF f finite");
    Check(typeOk, "cloth sampledType is Diffuse or Glossy reflection");
    Check(specOk, "cloth sampled lobes are non-specular");
    Check(anyAccepted, "cloth SampleF accepts at least one lane");
}

void
CheckClothConsistency()
{
    auto m = MakeCloth();
    const DifferentialGeometryP dg = MakeDG();
    const SpectrumWavelengthsP sw = MakeSW();
    const Vector3fP wo = MakeWoRefl();

    bool pdfOk = true, fOk = true, anyAccepted = false;
    for (const float u2 : { 0.25f, 0.75f })
        {
            BSDFSampleP s;
            m->SampleF(sw, wo, dg, FloatP(0.37f), FloatP(0.61f), FloatP(u2), &s,
                       TransportMode::Radiance, uint32_t(BSDFType::All),
                       MaskP(true));
            FloatP pdfEval = m->Pdf(sw, s.wi, wo, dg, uint32_t(BSDFType::All),
                                    TransportMode::Radiance, MaskP(true));
            BSDFEvalP ev;
            m->Eval(sw, s.wi, wo, dg, TransportMode::Radiance, &ev,
                    uint32_t(BSDFType::All), MaskP(true));
            for (size_t i = 0; i < PACKET_WIDTH; ++i)
                {
                    if (!(lane(s.pdf, i) > 0.f))
                        continue; // rejected lane
                    anyAccepted = true;
                    float a = lane(s.pdf, i), b = lane(pdfEval, i);
                    if (std::fabs(a - b) > 1e-4f * std::fabs(b) + 1e-7f)
                        {
                            std::cerr << "    [cloth pdf] u2=" << u2
                                      << " lane=" << i << " a=" << a
                                      << " b=" << b << std::endl;
                            pdfOk = false;
                        }
                    float fa = lane(s.f, i) * lane(s.pdf, i),
                          fb = lane(ev.f, i);
                    if (std::fabs(fa - fb) > 1e-3f * std::fabs(fb) + 1e-6f)
                        {
                            std::cerr << "    [cloth f] u2=" << u2
                                      << " lane=" << i << " a=" << fa
                                      << " b=" << fb << std::endl;
                            fOk = false;
                        }
                }
        }
    Check(pdfOk, "cloth SampleF pdf == Pdf()");
    Check(fOk, "cloth f * pdf == Eval().f (Radiance)");
    Check(anyAccepted, "cloth consistency sees accepted lanes");
}

void
CheckClothMaskReject()
{
    auto m = MakeCloth();
    const DifferentialGeometryP dg = MakeDG();
    const SpectrumWavelengthsP sw = MakeSW();
    const Vector3fP wo = MakeWoRefl();
    const uint32_t noRefl = ~uint32_t(BSDFType::DiffuseReflection)
                            & ~uint32_t(BSDFType::GlossyReflection);

    BSDFSampleP s;
    m->SampleF(sw, wo, dg, FloatP(0.37f), FloatP(0.61f), FloatP(0.44f), &s,
               TransportMode::Radiance, noRefl, MaskP(true));
    bool pdfZero = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (!(lane(s.pdf, i) == 0.f))
            pdfZero = false;
    Check(pdfZero, "cloth SampleF rejects without a reflection type");

    FloatP pdfEval
        = m->Pdf(sw, wo, wo, dg, noRefl, TransportMode::Radiance, MaskP(true));
    bool pdfEvalZero = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (!(lane(pdfEval, i) == 0.f))
            pdfEvalZero = false;
    Check(pdfEvalZero, "cloth Pdf() is zero without a reflection type");
}

// -----------------------------------------------------------------------
// D.6 scatter (full-sphere Schlick phase on a surface).
//
// Legacy SchlickScatter derives from BSDF directly: no side test, no ng
// Jacobian, no hemisphere gate, mode-independent. The folded SampleF
// multiplier equals R exactly and Eval.f is the raw phase value.
// -----------------------------------------------------------------------
std::shared_ptr<ScatterMaterial>
MakeScatter(float g)
{
    auto kd = std::make_shared<ConstantColorTexture>(
        RGBColorP(FloatP(0.8f), FloatP(0.8f), FloatP(0.8f)));
    auto gg = std::make_shared<ConstantFloatTexture>(FloatP(g));
    return std::make_shared<ScatterMaterial>(kd, gg);
}

// A deterministic pseudo-random scalar in [0,1) so the checks are stable.
// 64-bit LCG: a float-state LCG loses precision and correlates samples.
float
Lcg(uint64_t &state)
{
    state = state * 6364136223846793005ULL + 1442695040888963407ULL;
    return float((state >> 11) * (1.0 / 9007199254740992.0));
}

// Kd evaluated as a spectrum at the test SW; the constant RGB is not exactly
// 0.8 after spectral conversion, so compare against this rather than 0.8f.
SWCSpectrumP
ScatterKd(const DifferentialGeometryP &dg, const SpectrumWavelengthsP &sw)
{
    ConstantColorTexture kd(
        RGBColorP(FloatP(0.8f), FloatP(0.8f), FloatP(0.8f)));
    return kd.Evaluate(dg, sw, MaskP(true));
}

void
CheckScatterFlags()
{
    auto m = MakeScatter(0.f);
    const uint32_t expected = uint32_t(BSDFType::DiffuseReflection)
                              | uint32_t(BSDFType::FrontSide)
                              | uint32_t(BSDFType::BackSide);
    Check(m->flags() == expected,
          "scatter flags == DiffuseReflection | Front | Back");
}

void
CheckScatterSample()
{
    auto m = MakeScatter(0.f);
    const DifferentialGeometryP dg = MakeDG();
    const SpectrumWavelengthsP sw = MakeSW();
    const Vector3fP wo = MakeWoRefl();

    BSDFSampleP s;
    m->SampleF(sw, wo, dg, FloatP(0.37f), FloatP(0.61f), FloatP(0.5f), &s,
               TransportMode::Radiance, uint32_t(BSDFType::All), MaskP(true));

    bool pdfOk = true, fFinite = true, typeOk = true, specOk = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            if (!(lane(s.pdf, i) > 0.f))
                pdfOk = false;
            float x = lane(s.f, i);
            if (!(x >= 0.f) || !(x < 1e30f))
                fFinite = false;
            if (lane(s.sampledType, i) != uint32_t(BSDFType::DiffuseReflection))
                typeOk = false;
            if (lane(s.specular, i))
                specOk = false;
        }
    Check(pdfOk, "scatter SampleF pdf > 0 on every lane");
    Check(fFinite, "scatter SampleF f finite and non-negative");
    Check(typeOk, "scatter SampleF sampledType == DiffuseReflection");
    Check(specOk, "scatter SampleF specular == false");
}

// Folded f must equal Kd exactly (phase/pdf cancel), for any g.
void
CheckScatterFoldedF()
{
    bool allOk = true;
    for (float g : { -0.8f, 0.f, 0.8f })
        {
            auto m = MakeScatter(g);
            const DifferentialGeometryP dg = MakeDG();
            const SpectrumWavelengthsP sw = MakeSW();
            const Vector3fP wo = MakeWoRefl();
            BSDFSampleP s;
            m->SampleF(sw, wo, dg, FloatP(0.21f), FloatP(0.77f), FloatP(0.5f),
                       &s, TransportMode::Radiance, uint32_t(BSDFType::All),
                       MaskP(true));
            const SWCSpectrumP kd = ScatterKd(dg, sw);
            for (size_t i = 0; i < PACKET_WIDTH; ++i)
                {
                    if (std::fabs(lane(s.f, i) - lane(kd, i)) > 1e-4f)
                        allOk = false;
                }
        }
    Check(allOk, "scatter folded f == Kd for g in {-0.8,0,0.8}");
}

// Full-sphere: over many samples some directions land on both hemispheres
// (unlike a hemisphere-restricted diffuse lobe).
void
CheckScatterFullSphere()
{
    auto m = MakeScatter(0.f);
    const DifferentialGeometryP dg = MakeDG();
    const SpectrumWavelengthsP sw = MakeSW();
    const Vector3fP wo = MakeWoRefl();

    bool sawFront = false, sawBack = false;
    uint64_t state = 12345ULL;
    for (int n = 0; n < 64; ++n)
        {
            FloatP u0(FloatP(0.f)), u1(FloatP(0.f));
            for (size_t i = 0; i < PACKET_WIDTH; ++i)
                {
                    u0[i] = Lcg(state);
                    u1[i] = Lcg(state);
                }
            BSDFSampleP s;
            m->SampleF(sw, wo, dg, u0, u1, FloatP(0.f), &s,
                       TransportMode::Radiance, uint32_t(BSDFType::All),
                       MaskP(true));
            for (size_t i = 0; i < PACKET_WIDTH; ++i)
                {
                    // n == +Z; dot(wi, n) is the z component.
                    float dn = lane(s.wi, 2)[i];
                    if (dn > 0.f)
                        sawFront = true;
                    if (dn < 0.f)
                        sawBack = true;
                }
        }
    Check(sawFront && sawBack,
          "scatter samples land on both hemispheres (full sphere)");
}

// Pdf symmetry and analytic form: (1-k^2)/((1+k*Dot)^2*4pi), k=g(1.55-0.55g^2).
void
CheckScatterPdf()
{
    auto m = MakeScatter(0.6f);
    const DifferentialGeometryP dg = MakeDG();
    const SpectrumWavelengthsP sw = MakeSW();
    const Vector3fP wo = MakeWoRefl();
    const Vector3fP wi(FloatP(-0.4f), FloatP(0.5f), FloatP(-0.7f));

    const FloatP p1 = m->Pdf(sw, wi, wo, dg, uint32_t(BSDFType::All),
                             TransportMode::Radiance, MaskP(true));
    const FloatP p2 = m->Pdf(sw, wo, wi, dg, uint32_t(BSDFType::All),
                             TransportMode::Radiance, MaskP(true));
    bool symOk = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (std::fabs(lane(p1, i) - lane(p2, i)) > 1e-6f)
            symOk = false;
    Check(symOk, "scatter Pdf symmetric in (wo, wi)");

    const float g = 0.6f;
    const float k = g * (1.55f - 0.55f * g * g);
    // Dot(wo, wi) is the same for all lanes (constant vectors).
    float dotv = 0.f;
    for (int c = 0; c < 3; ++c)
        dotv += lane(wo, c)[0] * lane(wi, c)[0];
    const float compcost = 1.f + k * dotv;
    const float ref = (1.f - k * k) / (compcost * compcost * 4.f * float(PI));
    bool analyticOk = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (std::fabs(lane(p1, i) - ref) > 1e-5f)
            analyticOk = false;
    Check(analyticOk, "scatter Pdf matches analytic Schlick form");
}

// Eval.f == Kd * phase and is mode-independent (Radiance == Importance).
void
CheckScatterEval()
{
    auto m = MakeScatter(0.6f);
    const DifferentialGeometryP dg = MakeDG();
    const SpectrumWavelengthsP sw = MakeSW();
    const Vector3fP wo = MakeWoRefl();
    const Vector3fP wi(FloatP(-0.4f), FloatP(0.5f), FloatP(-0.7f));

    BSDFEvalP eR, eI;
    m->Eval(sw, wi, wo, dg, TransportMode::Radiance, &eR,
            uint32_t(BSDFType::All), MaskP(true));
    m->Eval(sw, wi, wo, dg, TransportMode::Importance, &eI,
            uint32_t(BSDFType::All), MaskP(true));

    const SWCSpectrumP kd = ScatterKd(dg, sw);
    bool modeOk = true, fOk = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            if (std::fabs(lane(eR.f, i) - lane(eI.f, i)) > 1e-6f)
                modeOk = false;
            // f == Kd * Pdf.
            float expected = lane(kd, i) * lane(eR.pdf, i);
            if (std::fabs(lane(eR.f, i) - expected) > 1e-5f)
                fOk = false;
        }
    Check(modeOk, "scatter Eval.f mode-independent (Radiance == Importance)");
    Check(fOk, "scatter Eval.f == Kd * phase pdf");
}

// Normalization: the phase depends only on c = Dot(wo, wi), so
//   int_sphere phase dw = 2*pi * int_{-1}^{1} phase(c) dc.
// Integrate deterministically (midpoint over c) to avoid Monte-Carlo variance
// on the forward-peaked lobe; the result must be 1 for every g.
void
CheckScatterNormalization()
{
    const DifferentialGeometryP dg = MakeDG();
    const SpectrumWavelengthsP sw = MakeSW();
    const Vector3fP wo = MakeWoRefl();
    // A fixed unit vector orthogonal to wo so Dot(wo, wi) == c exactly.
    const auto basis = coordinate_system(wo);
    const Vector3fP perp = basis.first;

    constexpr int kSteps = 4096;
    const double dc = 2.0 / kSteps;
    bool allOk = true;
    for (float g : { -0.8f, 0.f, 0.8f })
        {
            auto m = MakeScatter(g);
            double acc = 0.0;
            for (int n = 0; n < kSteps; n += int(PACKET_WIDTH))
                {
                    FloatP c(FloatP(0.f));
                    for (size_t i = 0; i < PACKET_WIDTH; ++i)
                        c[i] = float(-1.0 + (n + double(i) + 0.5) * dc);
                    const FloatP s = enoki::sqrt(
                        enoki::max(FloatP(1.f) - c * c, FloatP(0.f)));
                    const Vector3fP wi = c * wo + s * perp;
                    const FloatP p
                        = m->Pdf(sw, wi, wo, dg, uint32_t(BSDFType::All),
                                 TransportMode::Radiance, MaskP(true));
                    for (size_t i = 0; i < PACKET_WIDTH; ++i)
                        acc += double(lane(p, i)) * dc;
                }
            const double integral = acc * 2.0 * PI;
            if (std::fabs(integral - 1.0) > 1e-3)
                allOk = false;
        }
    Check(allOk, "scatter phase integrates to 1 over the sphere");
}

void
CheckScatterMaskReject()
{
    auto m = MakeScatter(0.f);
    const DifferentialGeometryP dg = MakeDG();
    const SpectrumWavelengthsP sw = MakeSW();
    const Vector3fP wo = MakeWoRefl();
    const uint32_t noDiffuse = ~uint32_t(BSDFType::DiffuseReflection);

    BSDFSampleP s;
    m->SampleF(sw, wo, dg, FloatP(0.37f), FloatP(0.61f), FloatP(0.5f), &s,
               TransportMode::Radiance, noDiffuse, MaskP(true));
    BSDFEvalP ev;
    m->Eval(sw, wo, wo, dg, TransportMode::Radiance, &ev, noDiffuse,
            MaskP(true));

    bool pdfZero = true, fZero = true, evalZero = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            if (!(lane(s.pdf, i) == 0.f))
                pdfZero = false;
            if (!(lane(s.f, i) == 0.f))
                fZero = false;
            if (!(lane(ev.f, i) == 0.f))
                evalZero = false;
        }
    Check(pdfZero && fZero,
          "scatter SampleF: mask without DiffuseReflection -> pdf/f 0");
    Check(evalZero, "scatter Eval: mask without DiffuseReflection -> f 0");
}

} // namespace

int
main()
{
    std::cout << "lux2 material check (D.1 matte, D.2 metal2, D.3 glass, "
                 "D.4 carpaint, D.5 cloth, D.6 scatter)\n";
    CheckFlags();
    CheckSample();
    CheckPdf();
    CheckLambertian();
    CheckOrenNayar();
    CheckMetal2Flags();
    CheckMetal2Sample();
    CheckMetal2PdfConsistency();
    CheckMetal2FresnelNormal();
    CheckGlassFlags();
    CheckGlassNormal();
    CheckGlassGrazing();
    CheckGlassTIR();
    CheckMatteMaskReject();
    CheckGlassMaskSelect();
    CheckCarPaintFlags();
    CheckCarPaintConsistency(false);
    CheckCarPaintConsistency(true);
    CheckCarPaintMaskReject();
    CheckClothFlags();
    CheckClothSample();
    CheckClothConsistency();
    CheckClothMaskReject();
    CheckScatterFlags();
    CheckScatterSample();
    CheckScatterFoldedF();
    CheckScatterFullSphere();
    CheckScatterPdf();
    CheckScatterEval();
    CheckScatterNormalization();
    CheckScatterMaskReject();

    if (g_failures == 0)
        {
            std::cout << "ALL MATERIAL CHECKS PASSED\n";
            return 0;
        }
    std::cout << g_failures << " MATERIAL CHECK(S) FAILED\n";
    return 1;
}
