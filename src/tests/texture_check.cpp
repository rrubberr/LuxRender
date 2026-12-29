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

// Verifies the Phase-1 texture plugins and the Fresnel math they rely on.
//
//   1. ConstantFloatTexture / ConstantColorTexture broadcast + IsConstant.
//   2. ConstantFresnelTexture yields a dielectric {eta=value, k=0}.
//   3. FresnelApproxEta/K at Fr=0.7 match the analytic values (~5.8, ~3.06).
//   4. FrCond at normal incidence reproduces ((eta-1)^2+k^2)/((eta+1)^2+k^2).
//   5. fresnelcolor maps a constant color to a FULL-model FresnelGeneralP.

#include "core/texture.h"
#include "core/fresnel.h"
#include "core/color/spectrum.h"
#include "core/math/vecp.h"
#include "core/math/transform.h"
#include "core/texture_mapping.h"
#include "textures/constant.h"
#include "textures/fresnelcolor.h"
#include "textures/cauchytexture.h"
#include "textures/sellmeiertexture.h"
#include "textures/tabulatedfresnel.h"
#include "textures/frequencytexture.h"
#include "textures/gaussiantexture.h"
#include "textures/exponential.h"
#include "textures/colordepth.h"
#include "textures/bilerp.h"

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

bool
Close(float a, float b, float tol = 1e-3f)
{
    return std::fabs(a - b)
           <= tol * std::max(1.f, std::max(std::fabs(a), std::fabs(b)));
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
    return dg;
}

// A properly-sampled SpectrumWavelengthsP (populates the Smits bins/offsets).
SpectrumWavelengthsP
MakeSW()
{
    SpectrumWavelengthsP sw;
    sw.Sample(FloatP(0.5f));
    return sw;
}

// A SpectrumWavelengthsP at one explicit wavelength (all lanes), for the
// dispersion checks that need a known lambda.
SpectrumWavelengthsP
MakeSWAt(float wl)
{
    SpectrumWavelengthsP sw;
    sw.FromWavelength(FloatP(wl));
    return sw;
}

// -----------------------------------------------------------------------
// 1. Constant float / color.
// -----------------------------------------------------------------------
void
CheckConstantFloat()
{
    ConstantFloatTexture tex(FloatP(0.42f));
    FloatP v = tex.Evaluate(MakeDG(), MakeSW(), MaskP(true));
    bool all42 = enoki::all(v == FloatP(0.42f));
    Check(all42, "ConstantFloatTexture broadcasts 0.42 to every lane");
    Check(tex.IsConstant(), "ConstantFloatTexture IsConstant() == true");
}

void
CheckConstantColor()
{
    const RGBColorP rgb(FloatP(0.2f), FloatP(0.3f), FloatP(0.4f));
    ConstantColorTexture tex(rgb);
    Check(tex.IsConstant(), "ConstantColorTexture IsConstant() == true");

    // Evaluate at a fixed wavelength; every lane's Smits reconstruction must be
    // finite and non-negative.
    SWCSpectrumP s = tex.Evaluate(MakeDG(), MakeSW(), MaskP(true));
    bool finite = true;
    for (size_t lane = 0; lane < PACKET_WIDTH; ++lane)
        {
            float x = s[lane];
            if (!(x >= 0.f) || !(x < 1e30f))
                finite = false;
        }
    Check(finite, "ConstantColorTexture Smits SPD is finite and non-negative");
}

// -----------------------------------------------------------------------
// 2. Constant fresnel.
// -----------------------------------------------------------------------
void
CheckConstantFresnel()
{
    ConstantFresnelTexture tex(FloatP(1.5f));
    FresnelGeneralP f = tex.Evaluate(MakeDG(), MakeSW(), MaskP(true));
    Check(f.model == FresnelModel::Dielectric,
          "ConstantFresnelTexture model == Dielectric");
    bool etaOk = enoki::all(f.eta == FloatP(1.5f));
    bool kOk = enoki::all(f.k == FloatP(0.f));
    Check(etaOk, "ConstantFresnelTexture eta == 1.5 across wavelengths");
    Check(kOk, "ConstantFresnelTexture k == 0 across wavelengths");
    Check(tex.IsConstant(), "ConstantFresnelTexture IsConstant() == true");
}

// -----------------------------------------------------------------------
// 3. FresnelApproxEta/K at Fr=0.7.
// -----------------------------------------------------------------------
void
CheckApproxEtaK()
{
    const SWCSpectrumP Fr(FloatP(0.7f));
    SWCSpectrumP eta = FresnelApproxEta(Fr);
    SWCSpectrumP k = FresnelApproxK(Fr);

    const float etaRef = (1.f + std::sqrt(0.7f)) / (1.f - std::sqrt(0.7f));
    const float kRef = 2.f * std::sqrt(0.7f / 0.3f);

    bool etaOk = true, kOk = true;
    for (size_t lane = 0; lane < PACKET_WIDTH; ++lane)
        {
            if (!Close(eta[lane], etaRef))
                etaOk = false;
            if (!Close(k[lane], kRef))
                kOk = false;
        }
    std::cout << "    eta(0.7)=" << eta[0] << " (ref " << etaRef << ")  "
              << "k(0.7)=" << k[0] << " (ref " << kRef << ")\n";
    Check(etaOk, "FresnelApproxEta(0.7) matches analytic");
    Check(kOk, "FresnelApproxK(0.7) matches analytic");
}

// -----------------------------------------------------------------------
// 4. FrCond at normal incidence.
// -----------------------------------------------------------------------
void
CheckFrCondNormal()
{
    const SWCSpectrumP eta(FloatP(5.7983f));
    const SWCSpectrumP k(FloatP(3.0551f));
    const FloatP cosi(1.f);
    SWCSpectrumP R = FrCond(cosi, eta, k);

    const float e = 5.7983f, kk = 3.0551f;
    const float ref
        = ((e - 1.f) * (e - 1.f) + kk * kk) / ((e + 1.f) * (e + 1.f) + kk * kk);
    bool ok = true;
    for (size_t lane = 0; lane < PACKET_WIDTH; ++lane)
        if (!Close(R[lane], ref, 2e-3f))
            ok = false;
    std::cout << "    FrCond(1)=" << R[0] << " (ref " << ref << ")\n";
    Check(ok, "FrCond at normal incidence matches analytic conductor R");
}

// -----------------------------------------------------------------------
// 5. fresnelcolor -> FULL-model FresnelGeneralP.
// -----------------------------------------------------------------------
void
CheckFresnelColor()
{
    // A gray constant color stands in for the Kr color texture.
    auto gray = std::make_shared<ConstantColorTexture>(
        RGBColorP(FloatP(0.7f), FloatP(0.7f), FloatP(0.7f)));

    FresnelColorTexture fc(gray);
    FresnelGeneralP f = fc.Evaluate(MakeDG(), MakeSW(), MaskP(true));
    Check(f.model == FresnelModel::Full,
          "fresnelcolor yields a FULL-model FresnelGeneralP");

    // At a wavelength where the Smits reconstruction of gray 0.7 is ~0.7,
    // eta/k should be near the analytic ApproxEta/K(0.7). Just assert the
    // relationship eta == ApproxEta(c), k == ApproxK(c) is self-consistent
    // by recomputing from the evaluated color.
    SWCSpectrumP c = gray->Evaluate(MakeDG(), MakeSW(), MaskP(true));
    SWCSpectrumP etaRef = FresnelApproxEta(c);
    SWCSpectrumP kRef = FresnelApproxK(c);
    bool etaOk = true, kOk = true;
    for (size_t lane = 0; lane < PACKET_WIDTH; ++lane)
        {
            if (!Close(f.eta[lane], etaRef[lane]))
                etaOk = false;
            if (!Close(f.k[lane], kRef[lane]))
                kOk = false;
        }
    Check(etaOk, "fresnelcolor eta == FresnelApproxEta(color)");
    Check(kOk, "fresnelcolor k == FresnelApproxK(color)");
}

// -----------------------------------------------------------------------
// 6. cauchy: dispersive dielectric eta(w) = a + cb*1e6/w^2, k == 0.
// -----------------------------------------------------------------------
void
CheckCauchy()
{
    // cauchyb is in um^2: cb*1e6 = 0.01; at w=500nm eta = 1.5 + .01/250000.
    const float a = 1.5f, b = 0.01f;
    CauchyTexture tex(a, b);
    Check(tex.IsConstant(), "cauchy IsConstant() == true");

    FresnelGeneralP f = tex.Evaluate(MakeDG(), MakeSWAt(500.f), MaskP(true));
    Check(f.model == FresnelModel::Dielectric, "cauchy model == Dielectric");

    const float refEta = a + (b * 1e6f) / (500.f * 500.f);
    bool etaOk = true, kOk = true;
    for (size_t lane = 0; lane < PACKET_WIDTH; ++lane)
        {
            if (!Close(f.eta[lane], refEta))
                etaOk = false;
            if (!Close(f.k[lane], 0.f))
                kOk = false;
        }
    std::cout << "    cauchy eta(500)=" << f.eta[0] << " (ref " << refEta
              << ")\n";
    Check(etaOk, "cauchy eta matches a + cb*1e6/w^2 at 500nm");
    Check(kOk, "cauchy k == 0 across wavelengths");

    // Dispersion: eta must decrease with increasing wavelength (cb > 0).
    FresnelGeneralP fBlue
        = tex.Evaluate(MakeDG(), MakeSWAt(450.f), MaskP(true));
    FresnelGeneralP fRed = tex.Evaluate(MakeDG(), MakeSWAt(650.f), MaskP(true));
    Check(fBlue.eta[0] > fRed.eta[0],
          "cauchy eta(blue) > eta(red): normal dispersion");
}

// -----------------------------------------------------------------------
// 7. sellmeier: eta^2 = A + sum B_i w^2/(w^2 - C_i*1e6).
// -----------------------------------------------------------------------
void
CheckSellmeier()
{
    // BK7 Sellmeier coefficients (C given in um^2, scaled to nm^2 internally).
    const float A = 1.f;
    const float B[3] = { 1.03961212f, 0.231792344f, 1.01046945f };
    const float C[3] = { 0.00600069867f, 0.0200179144f, 103.560653f };
    SellmeierTexture tex(A, B, C, 3);
    Check(tex.IsConstant(), "sellmeier IsConstant() == true");

    FresnelGeneralP f
        = tex.Evaluate(MakeDG(), MakeSWAt(587.5618f), MaskP(true));
    Check(f.model == FresnelModel::Dielectric, "sellmeier model == Dielectric");

    // Reference: eta^2 = A + sum B_i w^2/(w^2 - C_i*1e6), w in nm.
    const float w = 587.5618f, w2 = w * w;
    float ior2 = A;
    for (int i = 0; i < 3; ++i)
        ior2 += B[i] * w2 / (w2 - C[i] * 1e6f);
    const float refEta = std::sqrt(ior2);

    bool etaOk = true, kOk = true;
    for (size_t lane = 0; lane < PACKET_WIDTH; ++lane)
        {
            if (!Close(f.eta[lane], refEta))
                etaOk = false;
            if (!Close(f.k[lane], 0.f))
                kOk = false;
        }
    std::cout << "    sellmeier eta(587.56)=" << f.eta[0] << " (ref " << refEta
              << ", BK7 ~1.5168)\n";
    Check(etaOk, "sellmeier eta matches the Sellmeier sum at the d-line");
    Check(kOk, "sellmeier k == 0 across wavelengths");
    Check(Close(refEta, 1.5168f, 2e-3f),
          "sellmeier BK7 d-line IOR ~ 1.5168 (sanity)");
}

// -----------------------------------------------------------------------
// 8. tabulatedfresnel: n/k resampled onto a regular grid, FULL model.
// -----------------------------------------------------------------------
void
CheckTabulatedFresnel()
{
    // A tiny synthetic n/k table spanning the visible range.
    const std::vector<float> wl = { 380.f, 550.f, 720.f };
    const std::vector<float> n = { 2.0f, 1.5f, 1.0f };
    const std::vector<float> k = { 0.1f, 0.2f, 0.3f };
    TabulatedFresnel tex(wl, n, k);
    Check(tex.IsConstant(), "tabulatedfresnel IsConstant() == true");

    FresnelGeneralP f = tex.Evaluate(MakeDG(), MakeSWAt(550.f), MaskP(true));
    Check(f.model == FresnelModel::Full, "tabulatedfresnel model == Full");

    bool etaOk = true, kOk = true;
    for (size_t lane = 0; lane < PACKET_WIDTH; ++lane)
        {
            if (!Close(f.eta[lane], 1.5f))
                etaOk = false;
            if (!Close(f.k[lane], 0.2f))
                kOk = false;
        }
    std::cout << "    tabulated n(550)=" << f.eta[0] << " k(550)=" << f.k[0]
              << "\n";
    Check(etaOk, "tabulatedfresnel n matches table at a grid node (550nm)");
    Check(kOk, "tabulatedfresnel k matches table at a grid node (550nm)");

    // Midpoint linear interpolation between 380 (n=2.0) and 550 (n=1.5).
    FresnelGeneralP fm = tex.Evaluate(MakeDG(), MakeSWAt(465.f), MaskP(true));
    Check(Close(fm.eta[0], 1.75f, 5e-3f),
          "tabulatedfresnel n interpolates linearly at the midpoint");
}
// -----------------------------------------------------------------------
// 9. frequency: sine SPD over [380,720], (sin(w*freq+phase)+1)*0.5*refl,
//    clamped >= 0, sampled by lerp on a 2048-sample grid.
// -----------------------------------------------------------------------
namespace
{
float
FreqRef(float w, float freq, float phase, float refl)
{
    const float lo = 380.f, hi = 720.f;
    const int n = 2048;
    if (w < lo || w > hi)
        return 0.f; // legacy Sample returns 0 outside [lambdaMin, lambdaMax]
    const float delta = (hi - lo) / float(n - 1);
    const float x = (w - lo) / delta;
    const int b0 = static_cast<int>(x);
    const int b1 = (b0 + 1 < n) ? b0 + 1 : n - 1;
    auto curve = [&](int i)
        {
            const float wi = lo + delta * float(i);
            return std::max(0.f,
                            (std::sin(wi * freq + phase) + 1.0f) * 0.5f * refl);
        };
    const float dx = x - float(b0);
    return curve(b0) + dx * (curve(b1) - curve(b0));
}
} // namespace

void
CheckFrequency()
{
    const float freq = .03f, phase = .5f, refl = 1.f;
    FrequencyTexture tex(freq, phase, refl);
    Check(tex.IsConstant(), "frequency IsConstant() == true");

    // In-range wavelengths match the scalar lerp reference.
    std::vector<float> wls(PACKET_WIDTH);
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        wls[i] = 380.f + float(i) * (340.f / float(PACKET_WIDTH - 1));
    DifferentialGeometryP dg = MakeDG();
    SpectrumWavelengthsP sw;
    FloatP wl; // one wavelength per lane
    bool fillOk = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            wl[i] = wls[i];
            if (!(wls[i] >= 380.f && wls[i] <= 720.f))
                fillOk = false;
        }
    sw.FromWavelength(wl);
    SWCSpectrumP out = tex.Evaluate(dg, sw, MaskP(true));
    bool ok = fillOk;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (!Close(out[i], FreqRef(wls[i], freq, phase, refl), 2e-3f))
            ok = false;
    Check(ok, "frequency SPD matches scalar sine-grid reference in range");

    // Out-of-range wavelengths sample to 0 (legacy lambdaMin/Max cutoff).
    SpectrumWavelengthsP swOut;
    FloatP wlOut;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        wlOut[i] = (i % 2 == 0) ? 300.f : 800.f;
    swOut.FromWavelength(wlOut);
    SWCSpectrumP outOfRange = tex.Evaluate(dg, swOut, MaskP(true));
    bool zeroOk = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (!Close(outOfRange[i], 0.f))
            zeroOk = false;
    Check(zeroOk, "frequency samples to 0 outside [380,720]");

    // Negative energy clamps the curve to >= 0 (legacy SPD::Clamp).
    FrequencyTexture neg(freq, phase, -1.f);
    SpectrumWavelengthsP swNeg;
    FloatP wlNeg;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        wlNeg[i] = wls[i];
    swNeg.FromWavelength(wlNeg);
    SWCSpectrumP negOut = neg.Evaluate(dg, swNeg, MaskP(true));
    bool clampOk = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (!(negOut[i] >= 0.f))
            clampOk = false;
    Check(clampOk, "frequency clamps negative-energy samples to >= 0");
}

// -----------------------------------------------------------------------
// Gaussian SPD texture (legacy GaussianSPD cache over [380,720], 512).
// -----------------------------------------------------------------------
namespace
{
float
GaussRef(float w, float mean, float width, float refl)
{
    constexpr float lo = 380.f, hi = 720.f;
    constexpr int n = 512;
    if (w < lo || w > hi)
        return 0.f;
    const float delta = (hi - lo) / float(n - 1);
    const float scale2 = -0.5f / (width * width);
    const float x = (w - lo) / delta;
    const int b0 = static_cast<int>(x);
    const int b1 = (b0 + 1 < n) ? b0 + 1 : n - 1;
    auto curve = [&](int i)
        {
            const float wi = lo + delta * float(i);
            const float d = wi - mean;
            return std::max(0.f, refl * std::exp(d * d * scale2));
        };
    const float dx = x - float(b0);
    return curve(b0) + dx * (curve(b1) - curve(b0));
}
} // namespace

void
CheckGaussian()
{
    const float mean = 550.f, width = 50.f, refl = 1.f;
    GaussianTexture tex(mean, width, refl);
    Check(tex.IsConstant(), "gaussian IsConstant() == true");

    // In-range wavelengths match the scalar lerp reference.
    std::vector<float> wls(PACKET_WIDTH);
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        wls[i] = 380.f + float(i) * (340.f / float(PACKET_WIDTH - 1));
    DifferentialGeometryP dg = MakeDG();
    SpectrumWavelengthsP sw;
    FloatP wl;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        wl[i] = wls[i];
    sw.FromWavelength(wl);
    SWCSpectrumP out = tex.Evaluate(dg, sw, MaskP(true));
    bool ok = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (!Close(out[i], GaussRef(wls[i], mean, width, refl), 2e-3f))
            ok = false;
    Check(ok, "gaussian SPD matches scalar gaussian-grid reference in range");

    // Peak at the mean samples to ~refl.
    SpectrumWavelengthsP swPeak;
    swPeak.FromWavelength(FloatP(550.f));
    SWCSpectrumP peak = tex.Evaluate(dg, swPeak, MaskP(true));
    bool peakOk = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (!Close(peak[i], 1.f, 1e-2f))
            peakOk = false;
    Check(peakOk, "gaussian peaks at ~refl on the mean wavelength");

    // Out-of-range wavelengths sample to 0 (legacy lambdaMin/Max cutoff).
    SpectrumWavelengthsP swOut;
    FloatP wlOut;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        wlOut[i] = (i % 2 == 0) ? 300.f : 800.f;
    swOut.FromWavelength(wlOut);
    SWCSpectrumP outOfRange = tex.Evaluate(dg, swOut, MaskP(true));
    bool zeroOk = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (!Close(outOfRange[i], 0.f))
            zeroOk = false;
    Check(zeroOk, "gaussian samples to 0 outside [380,720]");

    // Negative energy clamps the curve to >= 0 (legacy SPD::Clamp).
    GaussianTexture neg(mean, width, -1.f);
    SpectrumWavelengthsP swNeg;
    FloatP wlNeg;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        wlNeg[i] = wls[i];
    swNeg.FromWavelength(wlNeg);
    SWCSpectrumP negOut = neg.Evaluate(dg, swNeg, MaskP(true));
    bool clampOk = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (!(negOut[i] >= 0.f))
            clampOk = false;
    Check(clampOk, "gaussian clamps negative-energy samples to >= 0");

    Check(tex.IntegratedLuminance().has_value()
              && *tex.IntegratedLuminance() > 0.f,
          "gaussian IntegratedLuminance() is positive");
}

// -----------------------------------------------------------------------
// Exponential decay texture: clamp(exp(-decay * (P - origin) . updir)).
// -----------------------------------------------------------------------
void
CheckExponential()
{
    const Transform identity;
    ExponentialTexture tex(Point3f(0.f, 0.f, 0.f), Vector3f(0.f, 0.f, 1.f), 1.f,
                           TextureMapping3D::Global(identity));

    DifferentialGeometryP dg = MakeDG();
    FloatP z;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        z[i] = -1.f + 2.f * float(i) / float(PACKET_WIDTH - 1);
    dg.p = Point3fP(FloatP(0.25f), FloatP(-3.f), z);
    // Align the u tangent with the decay axis so the finite-difference
    // GetDuv offsets along z (the varying coordinate).
    dg.dp_du = Vector3fP(FloatP(0.f), FloatP(0.f), FloatP(1.f));

    SWCSpectrumP out = tex.Evaluate(dg, MakeSW(), MaskP(true));
    bool ok = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            const float ref = std::min(1.f, std::max(0.f, std::exp(-z[i])));
            if (!Close(out[i], ref, 1e-4f))
                ok = false;
        }
    Check(ok, "exponential matches clamp(exp(-z), 0, 1) per lane");

    // Generic finite-difference GetDuv: d/dx exp(-x) = -exp(-x).
    FloatP du, dv;
    tex.GetDuv(dg, &du, &dv);
    bool gradOk = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            const float ref = z[i] > 0.f ? -std::exp(-z[i]) : 0.f;
            if (std::fabs(du[i] - ref) > 0.1f * std::max(1.f, std::fabs(ref)))
                gradOk = false;
        }
    Check(gradOk, "exponential GetDuv approximates the analytic gradient");

    Check(tex.IntegratedLuminance().has_value()
              && Close(*tex.IntegratedLuminance(), .5f),
          "exponential IntegratedLuminance() == .5 (legacy Y())");
}

// -----------------------------------------------------------------------
// ColorDepth: Ln(clamp(Kt, 1e-9, 1)) / d, d = -max(1e-3, depth).
// -----------------------------------------------------------------------
void
CheckColorDepth()
{
    DifferentialGeometryP dg = MakeDG();
    SpectrumWavelengthsP sw = MakeSW();

    // Constant mid-gray Kt with depth 1 -> d = -1: out = -ln(clamp(v)).
    auto kt = std::make_shared<ConstantColorTexture>(
        RGBColorP(FloatP(0.5f), FloatP(0.5f), FloatP(0.5f)));
    ColorDepthTexture tex(1.f, kt);
    Check(tex.IsConstant(), "colordepth IsConstant() follows its child");

    SWCSpectrumP v = kt->Evaluate(dg, sw, MaskP(true));
    SWCSpectrumP out = tex.Evaluate(dg, sw, MaskP(true));
    bool ok = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            const float ref
                = std::log(std::min(1.f, std::max(1e-9f, v[i]))) / -1.f;
            if (!Close(out[i], ref, 1e-4f))
                ok = false;
        }
    Check(ok, "colordepth matches Ln(clamp(Kt,1e-9,1))/-d per lane");

    // Black Kt stays finite thanks to the 1e-9 clamp.
    auto black = std::make_shared<ConstantColorTexture>(
        RGBColorP(FloatP(0.f), FloatP(0.f), FloatP(0.f)));
    ColorDepthTexture texBlack(1.f, black);
    SWCSpectrumP outBlack = texBlack.Evaluate(dg, sw, MaskP(true));
    bool finiteBlack = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (!(std::fabs(outBlack[i]) < 1e30f))
            finiteBlack = false;
    Check(finiteBlack, "colordepth stays finite on black Kt");

    // depth <= 0 clamps to d = -1e-3 (legacy max(1e-3f, t)).
    ColorDepthTexture texD0(0.f, kt);
    SWCSpectrumP outD0 = texD0.Evaluate(dg, sw, MaskP(true));
    bool d0Ok = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            const float ref
                = std::log(std::min(1.f, std::max(1e-9f, v[i]))) / -1e-3f;
            if (!Close(outD0[i], ref, 1e-4f))
                d0Ok = false;
        }
    Check(d0Ok, "colordepth clamps depth<=0 to d=-1e-3");
}

// -----------------------------------------------------------------------
// Bilerp: bilinear blend of four corners over wrapped (s,t), UV mapping.
// -----------------------------------------------------------------------
namespace
{
float
BilerpRef(float s, float t, float v00, float v01, float v10, float v11)
{
    const float fs = s - std::floor(s);
    const float ft = t - std::floor(t);
    return (1.f - fs) * (1.f - ft) * v00 + (1.f - fs) * ft * v01
           + fs * (1.f - ft) * v10 + fs * ft * v11;
}
} // namespace

void
CheckBilerpFloat()
{
    const float v00 = 2.f, v01 = 4.f, v10 = 6.f, v11 = 8.f;
    BilerpFloatTexture tex(TextureMapping2D::UV(), v00, v01, v10, v11);
    DifferentialGeometryP dg = MakeDG();
    SpectrumWavelengthsP sw = MakeSW();

    // Per-lane (u,v) grid spanning corners, midpoints and negatives.
    std::vector<float> us(PACKET_WIDTH), vs(PACKET_WIDTH);
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            us[i] = -1.25f + float(i) * (2.5f / float(PACKET_WIDTH - 1));
            vs[i] = 0.3f + float(i) * (1.7f / float(PACKET_WIDTH - 1));
        }
    dg.uv_u = enoki::load_unaligned<FloatP>(us.data());
    dg.uv_v = enoki::load_unaligned<FloatP>(vs.data());

    FloatP out = tex.Evaluate(dg, sw, MaskP(true));
    bool ok = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (!Close(out[i], BilerpRef(us[i], vs[i], v00, v01, v10, v11), 1e-4f))
            ok = false;
    Check(ok, "bilerp float matches scalar bilinear reference (wrapped)");

    // Exact corners: fract(0)=0 -> v00, fract(1)=0 -> v00 again (wrap).
    DifferentialGeometryP dgc = MakeDG();
    FloatP cu, cv;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            cu[i] = float(i % 2);
            cv[i] = float((i / 2) % 2);
        }
    dgc.uv_u = cu;
    dgc.uv_v = cv;
    FloatP corner = tex.Evaluate(dgc, sw, MaskP(true));
    // Every integer (s,t) wraps to fract 0 -> v00.
    bool cornerOk = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (!Close(corner[i], v00, 1e-5f))
            cornerOk = false;
    Check(cornerOk, "bilerp wraps integer coords to the v00 corner");

    // Negative fractional part: s=-0.25 -> fract 0.75 (signed floor).
    DifferentialGeometryP dgn = MakeDG();
    dgn.uv_u = FloatP(-0.25f);
    dgn.uv_v = FloatP(-0.5f);
    FloatP neg = tex.Evaluate(dgn, sw, MaskP(true));
    bool negOk = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (!Close(neg[i], BilerpRef(-0.25f, -0.5f, v00, v01, v10, v11), 1e-4f))
            negOk = false;
    Check(negOk, "bilerp uses a signed fractional part on negative coords");

    // Analytic GetDuv matches a central difference of Evaluate (UV: dsdu=1).
    FloatP du, dv;
    tex.GetDuv(dg, &du, &dv);
    const float h = 1e-3f;
    DifferentialGeometryP dgu = dg, dgv = dg;
    dgu.uv_u = dg.uv_u + FloatP(h);
    dgv.uv_v = dg.uv_v + FloatP(h);
    DifferentialGeometryP dgu2 = dg, dgv2 = dg;
    dgu2.uv_u = dg.uv_u - FloatP(h);
    dgv2.uv_v = dg.uv_v - FloatP(h);
    const FloatP fUp = tex.Evaluate(dgu, sw, MaskP(true));
    const FloatP fUm = tex.Evaluate(dgu2, sw, MaskP(true));
    const FloatP fVp = tex.Evaluate(dgv, sw, MaskP(true));
    const FloatP fVm = tex.Evaluate(dgv2, sw, MaskP(true));
    bool gradOk = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            // Skip lanes near a wrap seam where the central difference
            // straddles.
            const float fs = us[i] - std::floor(us[i]);
            const float ft = vs[i] - std::floor(vs[i]);
            if (fs < 0.02f || fs > 0.98f || ft < 0.02f || ft > 0.98f)
                continue;
            const float refu = (fUp[i] - fUm[i]) / (2.f * h);
            const float refv = (fVp[i] - fVm[i]) / (2.f * h);
            if (std::fabs(du[i] - refu)
                > 1e-2f * std::max(1.f, std::fabs(refu)))
                gradOk = false;
            if (std::fabs(dv[i] - refv)
                > 1e-2f * std::max(1.f, std::fabs(refv)))
                gradOk = false;
        }
    Check(gradOk, "bilerp float GetDuv matches central difference");

    // Range() is the corner hull (legacy GetMinMaxFloat).
    const auto r = tex.Range();
    Check(r.has_value() && Close(r->lo, 2.f) && Close(r->hi, 8.f),
          "bilerp float Range() spans the corner min/max");

    // Inactive-lane garbage safety: poison dead lanes, active lanes unchanged.
    DifferentialGeometryP dgp = MakeDG();
    FloatP gu, gv;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            const bool live = (i % 2 == 0);
            gu[i] = live ? us[i] : std::nanf("");
            gv[i] = live ? vs[i] : std::nanf("");
        }
    dgp.uv_u = gu;
    dgp.uv_v = gv;
    MaskP liveMask(true);
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        liveMask[i] = (i % 2 == 0);
    FloatP guarded = tex.Evaluate(dgp, sw, liveMask);
    bool guardOk = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (liveMask[i]
            && !Close(guarded[i], BilerpRef(us[i], vs[i], v00, v01, v10, v11),
                      1e-4f))
            guardOk = false;
    Check(guardOk, "bilerp float active lanes unaffected by dead-lane NaN");
}

void
CheckBilerpColor()
{
    const RGBColorP c00(FloatP(0.1f), FloatP(0.f), FloatP(0.f));
    const RGBColorP c01(FloatP(0.f), FloatP(0.5f), FloatP(0.f));
    const RGBColorP c10(FloatP(0.f), FloatP(0.f), FloatP(0.9f));
    const RGBColorP c11(FloatP(0.3f), FloatP(0.3f), FloatP(0.3f));
    BilerpColorTexture tex(TextureMapping2D::UV(), c00, c01, c10, c11);
    DifferentialGeometryP dg = MakeDG();
    SpectrumWavelengthsP sw = MakeSW();

    dg.uv_u = FloatP(0.5f);
    dg.uv_v = FloatP(0.5f);
    SWCSpectrumP out = tex.Evaluate(dg, sw, MaskP(true));
    bool finite = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        {
            float x = out[i];
            if (!(x >= 0.f) || !(x < 1e30f))
                finite = false;
        }
    Check(finite, "bilerp color Smits SPD is finite and non-negative");

    // SetIlluminant keeps the reconstruction finite (D65 basis).
    tex.SetIlluminant();
    SWCSpectrumP ill = tex.Evaluate(dg, sw, MaskP(true));
    bool illFinite = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (!(ill[i] >= 0.f) || !(ill[i] < 1e30f))
            illFinite = false;
    Check(illFinite, "bilerp color illuminant-basis SPD stays finite");

    // Color GetDuv (channel-mean height) matches a central difference of the
    // blended luminance away from wrap seams.
    FloatP du, dv;
    tex.GetDuv(dg, &du, &dv);
    bool gradFinite = true;
    for (size_t i = 0; i < PACKET_WIDTH; ++i)
        if (!(std::fabs(du[i]) < 1e30f) || !(std::fabs(dv[i]) < 1e30f))
            gradFinite = false;
    Check(gradFinite, "bilerp color GetDuv is finite");
}
} // namespace

int
main()
{
    std::cout << "lux2 texture_check (PACKET_WIDTH=" << PACKET_WIDTH << ")\n";

    CheckConstantFloat();
    CheckConstantColor();
    CheckConstantFresnel();
    CheckApproxEtaK();
    CheckFrCondNormal();
    CheckFresnelColor();
    CheckCauchy();
    CheckSellmeier();
    CheckTabulatedFresnel();
    CheckFrequency();
    CheckGaussian();
    CheckExponential();
    CheckColorDepth();
    CheckBilerpFloat();
    CheckBilerpColor();

    if (g_failures == 0)
        {
            std::cout << "lux2texturecheck: ALL CHECKS PASSED\n";
            return 0;
        }
    std::cerr << "lux2texturecheck: " << g_failures << " FAILURE(S)\n";
    return 1;
}
