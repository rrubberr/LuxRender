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

// Verifies the infinite (environment) light and its latlong mapping.

#include "lights/infinite.h"
#include "core/color/color.h"
#include "core/dynload.h"
#include "core/envmapping.h"
#include "core/mcdistribution.h"
#include "core/math/geometry.h"
#include "core/math/math.h"
#include "core/math/transform.h"
#include "core/math/vecp.h"
#include "core/mipmap.h"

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

// A constant white environment (no map), identity orientation.
std::shared_ptr<InfiniteLight>
MakeLight(float gain = 1.f)
{
    const RGBColorP white(FloatP(1.f), FloatP(1.f), FloatP(1.f));
    return std::make_shared<InfiniteLight>(white, /*map=*/nullptr, gain,
                                           /*gamma=*/1.f, Transform());
}

// A small latlong HDR map: mostly dim with one bright cell, so importance
// sampling has something to concentrate on.
std::shared_ptr<MIPMap>
MakeBrightSpotMap(int nu = 16, int nv = 8)
{
    std::vector<float> data(size_t(nu) * nv * 3, 0.01f);
    const int bu = nu / 2, bv = nv / 2;
    for (int c = 0; c < 3; ++c)
        data[(size_t(bv) * nu + bu) * 3 + c] = 100.f;
    return std::make_shared<MIPMap>(ImageFilterType::Bilinear, nu, nv, 3,
                                    &data[0]);
}

// An environment light over `map`; when importanceSample, build and attach the
// luminance distribution (the "infinitesample" path).
std::shared_ptr<InfiniteLight>
MakeMapLight(const std::shared_ptr<MIPMap> &map, bool importanceSample)
{
    const RGBColorP white(FloatP(1.f), FloatP(1.f), FloatP(1.f));
    std::shared_ptr<const Distribution2D> distrib;
    if (importanceSample)
        distrib = InfiniteLight::BuildDistribution(*map, /*gamma=*/1.f,
                                                   /*maxRes=*/500);
    return std::make_shared<InfiniteLight>(white, map, 1.f, 1.f, Transform(),
                                           std::move(distrib));
}

} // namespace

int
main()
{
    std::cout << "lux2 infinite_light_check" << std::endl;

    // ---- 1. flags / infinite --------------------------------------------
    {
        auto light = MakeLight();
        Check(light->flags() == uint32_t(BSDFType::DiffuseReflection),
              "flags() == DiffuseReflection");
        Check(light->IsInfinite(), "IsInfinite() == true");
        Check(light->TotalArea() == 0.f, "TotalArea() == 0 (no surface)");
    }

    // ---- 2. Sample_Li: unit dir, pdf == 1/(4pi), sphere coverage --------
    {
        auto light = MakeLight();
        Point3fP p(FloatP(0.f), FloatP(0.f), FloatP(0.f));
        Normal3fP n(FloatP(0.f), FloatP(0.f), FloatP(1.f));
        SpectrumWavelengthsP sw;
        sw.Sample(FloatP(0.5f));

        bool anyPosZ = false, anyNegZ = false, anyPosX = false, anyNegX = false;
        bool allUnit = true, allPdf = true;
        for (int i = 0; i < 64; ++i)
            {
                FloatP u0(FloatP((i + 0.5f) / 64.f));
                FloatP u1(FloatP(std::fmod(i * 0.6180339887f, 1.f)));
                Point3fP lightP;
                Vector3fP wi;
                Normal3fP lightN;
                FloatP pdf;
                SWCSpectrumP Le;
                light->Sample_Li(sw, p, n, u0, u1, FloatP(0.f), &lightP, &wi,
                                 &lightN, &pdf, &Le);
                const FloatP len = enoki::sqrt(enoki::dot(wi, wi));
                if (std::abs(len[0] - 1.f) > 1e-4f)
                    allUnit = false;
                if (std::abs(pdf[0] - INV_FOURPI) > 1e-6f)
                    allPdf = false;
                if (wi.z()[0] > 0.1f)
                    anyPosZ = true;
                if (wi.z()[0] < -0.1f)
                    anyNegZ = true;
                if (wi.x()[0] > 0.1f)
                    anyPosX = true;
                if (wi.x()[0] < -0.1f)
                    anyNegX = true;
            }
        Check(allUnit, "Sample_Li directions are unit length");
        Check(allPdf, "Sample_Li pdf == 1/(4*PI)");
        Check(anyPosZ && anyNegZ && anyPosX && anyNegX,
              "Sampled directions cover the sphere");
    }

    // ---- 3. Pdf_L / Pdf_Escape constant and consistent ------------------
    {
        auto light = MakeLight();
        Point3fP p(FloatP(1.f), FloatP(2.f), FloatP(3.f));
        Normal3fP n(FloatP(0.f), FloatP(0.f), FloatP(1.f));
        Point3fP lp(FloatP(9.f), FloatP(9.f), FloatP(9.f));
        Normal3fP ln(FloatP(0.f), FloatP(1.f), FloatP(0.f));
        FloatP pdfL = light->Pdf_L(p, n, lp, ln);
        Check(std::abs(pdfL[0] - INV_FOURPI) < 1e-6f, "Pdf_L == 1/(4*PI)");

        // Independent of position/normal.
        FloatP pdfL2 = light->Pdf_L(
            Point3fP(FloatP(-5.f), FloatP(0.f), FloatP(0.f)),
            Normal3fP(FloatP(1.f), FloatP(0.f), FloatP(0.f)), lp, ln);
        Check(std::abs(pdfL2[0] - INV_FOURPI) < 1e-6f,
              "Pdf_L independent of position/normal");

        // Pdf_Escape matches Pdf_L for the uniform env.
        Vector3fP wi(FloatP(0.f), FloatP(0.f), FloatP(1.f));
        FloatP pdfE = light->Pdf_Escape(p, n, wi, MaskP(true), MaskP(true));
        Check(std::abs(pdfE[0] - INV_FOURPI) < 1e-6f,
              "Pdf_Escape == Pdf_L (uniform env)");
    }

    // ---- 4. Le is direction-independent for a constant tint -------------
    {
        auto light = MakeLight();
        SpectrumWavelengthsP sw;
        sw.FromWavelength(FloatP(550.f)); // nm
        DifferentialGeometryP dg;
        const Vector3fP d1(FloatP(1.f), FloatP(0.f), FloatP(0.f));
        const Vector3fP d2(FloatP(0.f), FloatP(0.f), FloatP(-1.f));
        const SWCSpectrumP a = light->Le(dg, sw, -d1);
        const SWCSpectrumP b = light->Le(dg, sw, -d2);
        Check(std::abs(a[0] - b[0]) < 1e-5f,
              "Constant env Le is direction-independent");
        // A white illuminant tint of 1 is non-black at any wavelength.
        Check(a[0] > 0.f && b[0] > 0.f, "White env Le is non-zero");
    }

    // ---- 5. Power == meanY * pi * 4pi * R^2 (white, gain 1, R=1) --------
    {
        auto light = MakeLight();
        const float expected = 1.f * PI * 4.f * PI * 1.f;
        Check(std::abs(light->Power() - expected) < 1e-3f,
              "Power() == 4*pi^2 for white env, R=1");
    }

    // ---- 6. Latlong round-trip and pdf consistency ----------------------
    {
        bool ok = true, pdfOk = true;
        for (int i = 0; i < 32; ++i)
            {
                const float s = (i + 0.5f) / 32.f;
                const float t = 0.05f + 0.9f * (i + 0.5f) / 32.f; // avoid poles
                FloatP ps(s), pt(t);
                FloatP pdfFwd;
                const Vector3fP w = FromLatLong(ps, pt, &pdfFwd);
                FloatP s2, t2, pdfBack;
                ToLatLong(w, &s2, &t2, &pdfBack);
                if (std::abs(s2[0] - s) > 1e-4f || std::abs(t2[0] - t) > 1e-4f)
                    ok = false;
                if (std::abs(pdfFwd[0] - pdfBack[0]) > 1e-4f)
                    pdfOk = false;
            }
        Check(ok, "FromLatLong/ToLatLong round-trip away from poles");
        Check(pdfOk, "Latlong pdf agrees in both directions");
    }

    // ---- 7. registration: both plugin names present ---------------------
    {
        auto &reg = DynamicLoader::registeredLights();
        Check(reg.count("infinite") == 1, "'infinite' registered");
        Check(reg.count("infinitesample") == 1, "'infinitesample' registered");
    }

    // ---- 8. IS pdf normalizes: E[1/pdf] over the sphere == 4*pi ---------
    // Sampling directions from the IS density and averaging 1/pdf estimates
    // int_{S2} p(w) * (1/p(w)) dw = int dw = 4*pi. A golden-ratio sequence
    // keeps this deterministic and low-noise.
    {
        auto map = MakeBrightSpotMap();
        auto light = MakeMapLight(map, /*importanceSample=*/true);
        SpectrumWavelengthsP sw;
        sw.FromWavelength(FloatP(550.f));
        Point3fP p(FloatP(0.f), FloatP(0.f), FloatP(0.f));
        Normal3fP n(FloatP(0.f), FloatP(0.f), FloatP(1.f));

        const int N = 20000;
        double sumInvPdf = 0.0;
        for (int i = 0; i < N; ++i)
            {
                // Double-precision sequence: float(i * k) loses most fractional
                // bits as i grows, biasing the low-discrepancy sample.
                FloatP u0(FloatP(float(std::fmod(i * 0.7548776662, 1.0))));
                FloatP u1(FloatP(float(std::fmod(i * 0.5698402910, 1.0))));
                Point3fP lightP;
                Vector3fP wi;
                Normal3fP lightN;
                FloatP pdf;
                SWCSpectrumP Le;
                light->Sample_Li(sw, p, n, u0, u1, FloatP(0.f), &lightP, &wi,
                                 &lightN, &pdf, &Le);
                if (pdf[0] > 0.f)
                    sumInvPdf += 1.0 / double(pdf[0]);
            }
        const double meanInvPdf = sumInvPdf / double(N);
        const double fourPi = 4.0 * PI;
        Check(std::abs(meanInvPdf - fourPi) < 0.05 * fourPi,
              "IS pdf normalizes: E[1/pdf] ~= 4*pi");
    }

    // ---- 9. IS is unbiased: same integral as uniform sampling -----------
    // Both estimators target int_{S2} Le(w) dw. With enough samples their
    // means agree within Monte-Carlo noise.
    {
        auto map = MakeBrightSpotMap();
        auto isLight = MakeMapLight(map, /*importanceSample=*/true);
        auto uniLight = MakeMapLight(map, /*importanceSample=*/false);
        SpectrumWavelengthsP sw;
        sw.FromWavelength(FloatP(550.f));
        Point3fP p(FloatP(0.f), FloatP(0.f), FloatP(0.f));
        Normal3fP n(FloatP(0.f), FloatP(0.f), FloatP(1.f));

        const int N = 40000;
        double sumIS = 0.0, sumUni = 0.0;
        for (int i = 0; i < N; ++i)
            {
                FloatP u0(FloatP(float(std::fmod(i * 0.7548776662, 1.0))));
                FloatP u1(FloatP(float(std::fmod(i * 0.5698402910, 1.0))));
                Point3fP lightP;
                Vector3fP wi;
                Normal3fP lightN;
                FloatP pdf;
                SWCSpectrumP Le;
                isLight->Sample_Li(sw, p, n, u0, u1, FloatP(0.f), &lightP, &wi,
                                   &lightN, &pdf, &Le);
                if (pdf[0] > 0.f)
                    sumIS += double(Le[0]) / double(pdf[0]);

                Point3fP lightP2;
                Vector3fP wi2;
                Normal3fP lightN2;
                FloatP pdf2;
                SWCSpectrumP Le2;
                uniLight->Sample_Li(sw, p, n, u0, u1, FloatP(0.f), &lightP2,
                                    &wi2, &lightN2, &pdf2, &Le2);
                if (pdf2[0] > 0.f)
                    sumUni += double(Le2[0]) / double(pdf2[0]);
            }
        const double meanIS = sumIS / double(N);
        const double meanUni = sumUni / double(N);
        Check(meanIS > 0.0 && meanUni > 0.0, "Integral estimators non-zero");
        Check(std::abs(meanIS - meanUni) < 0.15 * meanUni,
              "IS and uniform estimate the same integral (unbiased)");
    }

    // ---- 10. IS reduces variance on a bright-spot map -------------------
    // The whole point of importance sampling: for the same target integral the
    // IS estimator's variance is lower than uniform sampling's.
    {
        auto map = MakeBrightSpotMap();
        auto isLight = MakeMapLight(map, /*importanceSample=*/true);
        auto uniLight = MakeMapLight(map, /*importanceSample=*/false);
        SpectrumWavelengthsP sw;
        sw.FromWavelength(FloatP(550.f));
        Point3fP p(FloatP(0.f), FloatP(0.f), FloatP(0.f));
        Normal3fP n(FloatP(0.f), FloatP(0.f), FloatP(1.f));

        const int N = 40000;
        double s1IS = 0.0, s2IS = 0.0, s1Uni = 0.0, s2Uni = 0.0;
        for (int i = 0; i < N; ++i)
            {
                FloatP u0(FloatP(float(std::fmod(i * 0.7548776662, 1.0))));
                FloatP u1(FloatP(float(std::fmod(i * 0.5698402910, 1.0))));
                Point3fP lightP;
                Vector3fP wi;
                Normal3fP lightN;
                FloatP pdf;
                SWCSpectrumP Le;
                isLight->Sample_Li(sw, p, n, u0, u1, FloatP(0.f), &lightP, &wi,
                                   &lightN, &pdf, &Le);
                if (pdf[0] > 0.f)
                    {
                        const double v = double(Le[0]) / double(pdf[0]);
                        s1IS += v;
                        s2IS += v * v;
                    }
                Point3fP lightP2;
                Vector3fP wi2;
                Normal3fP lightN2;
                FloatP pdf2;
                SWCSpectrumP Le2;
                uniLight->Sample_Li(sw, p, n, u0, u1, FloatP(0.f), &lightP2,
                                    &wi2, &lightN2, &pdf2, &Le2);
                if (pdf2[0] > 0.f)
                    {
                        const double v = double(Le2[0]) / double(pdf2[0]);
                        s1Uni += v;
                        s2Uni += v * v;
                    }
            }
        const double mIS = s1IS / N, varIS = s2IS / N - mIS * mIS;
        const double mUni = s1Uni / N, varUni = s2Uni / N - mUni * mUni;
        Check(varIS < varUni, "IS variance < uniform variance (bright spot)");
    }

    // ---- 11. Pdf_Escape(wi) == Sample_Li pdf for the same direction ------
    // MIS feeds Pdf_Escape the escape ray's direction (core.d), which is the
    // same toward-environment vector Sample_Li stores as wi. They must agree
    // lane-for-lane; a sign flip here silently corrupts MIS but is invisible
    // for a uniform env, so test it on an importance-sampled light.
    {
        auto map = MakeBrightSpotMap();
        auto light = MakeMapLight(map, /*importanceSample=*/true);
        SpectrumWavelengthsP sw;
        sw.FromWavelength(FloatP(550.f));
        Point3fP p(FloatP(0.f), FloatP(0.f), FloatP(0.f));
        Normal3fP n(FloatP(0.f), FloatP(0.f), FloatP(1.f));

        bool ok = true;
        int tested = 0;
        for (int i = 0; i < 512; ++i)
            {
                FloatP u0(FloatP(float(std::fmod(i * 0.7548776662, 1.0))));
                FloatP u1(FloatP(float(std::fmod(i * 0.5698402910, 1.0))));
                Point3fP lightP;
                Vector3fP wi;
                Normal3fP lightN;
                FloatP pdf;
                SWCSpectrumP Le;
                light->Sample_Li(sw, p, n, u0, u1, FloatP(0.f), &lightP, &wi,
                                 &lightN, &pdf, &Le);
                if (!(pdf[0] > 0.f))
                    continue;
                // core.d points toward the environment == wi from Sample_Li.
                FloatP pdfE
                    = light->Pdf_Escape(p, n, wi, MaskP(true), MaskP(true));
                const double rel = std::abs(double(pdfE[0]) - double(pdf[0]))
                                   / double(pdf[0]);
                if (rel > 1e-4)
                    ok = false;
                ++tested;
            }
        Check(tested > 256, "Pdf_Escape consistency: enough samples tested");
        Check(ok, "Pdf_Escape(wi) == Sample_Li pdf (IS light, no sign flip)");
    }

    std::cout << (g_failures == 0 ? "ALL PASS" : "FAILURES") << " ("
              << g_failures << ")" << std::endl;
    return g_failures == 0 ? 0 : 1;
}
