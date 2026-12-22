/***************************************************************************
 *   Copyright (C) 1998-2026 by authors (see AUTHORS.txt)                  *
 *                                                                         *
 *   This file is part of LuxRender.                                       *
 *                                                                         *
 *   LuxRender is free software; you can redistribute it and/or modify     *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 3 of the License, or     *
 *   any later version.                                                    *
 *                                                                         *
 *   LuxRender is distributed in the hope that it will be useful,          *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the          *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program. If not, see <http://www.gnu.org/licenses/>   *
 *                                                                         *
 *   This project is based on PBRT; see <http://www.pbrt.org>              *
 ***************************************************************************/

#include "materials/glossy.h"

#include "core/bsdf_util.h"
#include "core/color/schlick_distribution.h"
#include "core/dynload.h"
#include "core/material_util.h"
#include "core/math/math.h"
#include "core/register.h"
#include "core/sampling.h"
#include "materials/coating_util.h"

#include <enoki/array.h>

namespace lux2
{

    namespace
    {
        using coating::coatingAbsorption;
        using coating::Frame;
        using coating::makeFrame;
        using coating::slick; // == FresnelBlend::SchlickFresnel

        // Coefficient resolution (legacy Glossy::GetBSDF, lordcrc clamps).
        // NOTE: lossy does NOT clamp roughness so r == 0 yields D == INF!
        struct Coeffs
        {
            SWCSpectrumP d, s, a; // diffuse, index modulated spec, absorption
            FloatP roughness, anisotropy, depth;
        };

        inline Coeffs evaluateCoeffs(const DifferentialGeometryP &dg,
                                     const SpectrumWavelengthsP &sw,
                                     MaskP active,
                                     const std::shared_ptr<ColorTexture> &Kd,
                                     const std::shared_ptr<ColorTexture> &Ks,
                                     const std::shared_ptr<ColorTexture> &Ka,
                                     const std::shared_ptr<FloatTexture> &index,
                                     const std::shared_ptr<FloatTexture> &depth,
                                     const std::shared_ptr<FloatTexture> &nu,
                                     const std::shared_ptr<FloatTexture> &nv)
        {
            Coeffs c;
            c.d = min(max(Kd->Evaluate(dg, sw, active), FloatP(0.f)),
                      FloatP(1.f));

            // index > 0 folds the Schlick normal incidence term into Ks.
            const FloatP i = index->Evaluate(dg, sw, active);
            const FloatP ti = (i - FloatP(1.f)) / (i + FloatP(1.f));
            c.s = Ks->Evaluate(dg, sw, active);
            c.s = select(i > FloatP(0.f), c.s * (ti * ti), c.s);
            c.s = min(max(c.s, FloatP(0.f)), FloatP(1.f));

            c.a = min(max(Ka->Evaluate(dg, sw, active), FloatP(0.f)),
                      FloatP(1.f));

            const FloatP u = nu->Evaluate(dg, sw, active);
            const FloatP v = nv->Evaluate(dg, sw, active);
            const FloatP u2 = sqr(u), v2 = sqr(v);
            c.roughness = u * v;
            // Signed anisotropy in [-1, 1].
            c.anisotropy =
                select(u2 < v2, FloatP(1.f) - u2 / max(v2, EPS_DENOM),
                       v2 / max(u2, EPS_DENOM) - FloatP(1.f));
            c.depth = depth->Evaluate(dg, sw, active);
            return c;
        }

        // FresnelBlend diffuse S-cosine factor 1 - (1 - c/2)^5.
        inline FloatP scos(const FloatP &c)
        {
            const FloatP t = max(FloatP(1.f) - FloatP(0.5f) * c, FloatP(0.f));
            return FloatP(1.f) - sqr(sqr(t)) * t;
        }

        // Half vector of (a, b), normalized and flipped to z > 0.
        inline Vector3fP blendH(const Vector3fP &a, const Vector3fP &b)
        {
            Vector3fP h = a + b;
            h = h * rsqrt(max(dot(h, h), EPS_DENOM));
            return select(h.z() < FloatP(0.f), -h, h);
        }

        // FresnelBlend::F at local (a, b).
        inline SWCSpectrumP blendFEval(const SchlickDistribution &md,
                                       const SWCSpectrumP &Rd,
                                       const SWCSpectrumP &Rs,
                                       const SWCSpectrumP &aAbs,
                                       const Vector3fP &a, const Vector3fP &b)
        {
            const FloatP cosi = abs(b.z()), coso = abs(a.z());
            // Diffuse scos(i)*scos(o) * coso*28/(23*pi) * a*Rd*(1-Rs).
            const SWCSpectrumP fd =
                scos(cosi) * scos(coso) *
                (coso * (FloatP(28.f) / (FloatP(23.f) * PI))) * aAbs * Rd *
                (FloatP(1.f) - Rs);
            // Specular D(H)*coso/(4*cosih*max(cosi,coso)) * slick(Rs, cosih).
            const Vector3fP H = blendH(a, b);
            const FloatP cosih = abs(dot(b, H));
            const SWCSpectrumP fs =
                md.D(H) * coso /
                (FloatP(4.f) * max(cosih, EPS_DENOM) *
                     max(max(cosi, coso), EPS_DENOM)) *
                slick(Rs, cosih);
            return fd + fs;
        }

        // FresnelBlend::Pdf(reference, other) same hemisphere only.
        inline FloatP blendPdf(const SchlickDistribution &md,
                               const Vector3fP &refL, const Vector3fP &otherL)
        {
            const MaskP sameHemi = refL.z() * otherL.z() > FloatP(0.f);
            const Vector3fP H = blendH(refL, otherL);
            const FloatP pdf =
                FloatP(0.5f) * (abs(otherL.z()) * INVPI +
                                md.Pdf(H) /
                                    (FloatP(4.f) *
                                     max(abs(dot(refL, H)), EPS_DENOM)));
            return select(sameHemi, pdf, FloatP(0.f));
        }
    } // namespace

    void GlossyMaterial::SampleF(const SpectrumWavelengthsP &sw,
                                 const Vector3fP &wo,
                                 const DifferentialGeometryP &dg,
                                 const FloatP &u0, const FloatP &u1,
                                 const FloatP &, BSDFSampleP *sample,
                                 TransportMode mode, uint32_t typeMask,
                                 MaskP active) const
    {
        if (none(active))
            return;
        // Single BxDF typed REFLECTION|GLOSSY.
        if (!(typeMask & uint32_t(BSDFType::GlossyReflection)))
        {
            enoki::masked(sample->pdf, active) = FloatP(0.f);
            enoki::masked(sample->f, active) = SWCSpectrumP(0.f);
            return;
        }

        const Coeffs c = evaluateCoeffs(dg, sw, active, m_Kd, m_Ks, m_Ka,
                                        m_index, m_depth, m_nu, m_nv);
        const SchlickDistribution md(c.roughness, c.anisotropy);
        const Frame fr = makeFrame(dg);
        const Vector3fP woL = fr.toLocal(wo);

        // Legacy u1 *= 2; diffuse branch on the doubled value.
        const FloatP u1d = u0 * FloatP(2.f);
        const MaskP pickDiffuse = u1d < FloatP(1.f);

        // Diffuse cosine sample, flip into wo's hemisphere.
        FloatP px, py;
        concentricSampleDisk(u1d, u1, &px, &py);
        Vector3fP wiD(px, py, sqrt(max(FloatP(1.f) - px * px - py * py,
                                       FloatP(0.f))));
        enoki::masked(wiD, woL.z() < FloatP(0.f)) =
            Vector3fP(wiD.x(), wiD.y(), -wiD.z());

        // Specular sample H, reflect.
        const FloatP u1m = clamp(u1d - FloatP(1.f), FloatP(0.f), FloatP(1.f));
        Vector3fP whL;
        FloatP dummy, specPdfH;
        md.SampleH(u1m, u1, &whL, &dummy, &specPdfH);
        const Vector3fP wiS = whL * (FloatP(2.f) * dot(woL, whL)) - woL;

        const Vector3fP wiL = select(pickDiffuse, wiD, wiS);
        const Vector3fP H = blendH(woL, wiL);
        // Combined 50/50 density.
        const FloatP pdf =
            FloatP(0.5f) * (abs(wiL.z()) * INVPI +
                            md.Pdf(H) /
                                (FloatP(4.f) *
                                 max(abs(dot(woL, H)), EPS_DENOM)));

        // Legacy F(*wi, wo) in Radiance, F(wo, *wi) in Importance.
        const bool rad = mode == TransportMode::Radiance;
        const Vector3fP eA = rad ? wiL : woL;
        const Vector3fP eB = rad ? woL : wiL;
        const SWCSpectrumP aAbs =
            coatingAbsorption(c.a, c.depth, abs(eB.z()), abs(eA.z()));
        SWCSpectrumP f =
            blendFEval(md, c.d, c.s, aAbs, eA, eB) / max(pdf, EPS_DENOM);

        // SingleBSDF.
        const Vector3fP wi = fr.toWorld(wiL);
        const FloatP st = sideTest(wo, wi, dg);
        f = f * modeJacobian(mode, st);
        const MaskP ok = active && (pdf > FloatP(0.f)) && (st > FloatP(0.f));
        f = select(ok, f, SWCSpectrumP(0.f));
        f = applyEnergyCap(f, m_energyCap);

        enoki::masked(sample->wi, active) = wi;
        enoki::masked(sample->f, active) = f;
        enoki::masked(sample->pdf, active) = select(ok, pdf, FloatP(0.f));
        enoki::masked(sample->eta, active) = FloatP(1.f);
        enoki::masked(sample->sampledType, active) =
            UInt32P(uint32_t(BSDFType::GlossyReflection));
        enoki::masked(sample->specular, active) = MaskP(false);
    }

    FloatP GlossyMaterial::Pdf(const SpectrumWavelengthsP &sw,
                               const Vector3fP &wi, const Vector3fP &wo,
                               const DifferentialGeometryP &dg,
                               uint32_t typeMask, TransportMode,
                               MaskP active) const
    {
        if (!(typeMask & uint32_t(BSDFType::GlossyReflection)))
            return FloatP(0.f);
        const Coeffs c = evaluateCoeffs(dg, sw, active, m_Kd, m_Ks, m_Ka,
                                        m_index, m_depth, m_nu, m_nv);
        const SchlickDistribution md(c.roughness, c.anisotropy);
        const Frame fr = makeFrame(dg);
        return blendPdf(md, fr.toLocal(wo), fr.toLocal(wi));
    }

    void GlossyMaterial::Eval(const SpectrumWavelengthsP &sw,
                              const Vector3fP &wi, const Vector3fP &wo,
                              const DifferentialGeometryP &dg,
                              TransportMode mode, BSDFEvalP *out,
                              uint32_t typeMask, MaskP active) const
    {
        if (none(active))
            return;
        enoki::masked(out->f, active) = SWCSpectrumP(0.f);
        enoki::masked(out->pdf, active) = FloatP(0.f);
        enoki::masked(out->pdfRev, active) = FloatP(0.f);
        if (!(typeMask & uint32_t(BSDFType::GlossyReflection)))
            return;

        const Coeffs c = evaluateCoeffs(dg, sw, active, m_Kd, m_Ks, m_Ka,
                                        m_index, m_depth, m_nu, m_nv);
        const SchlickDistribution md(c.roughness, c.anisotropy);
        const Frame fr = makeFrame(dg);
        // Legacy (sw, woW=light, wiW=eye, reverse=true).
        const Vector3fP lightL = fr.toLocal(wi), eyeL = fr.toLocal(wo);
        const SWCSpectrumP aAbs =
            coatingAbsorption(c.a, c.depth, abs(eyeL.z()), abs(lightL.z()));

        const FloatP st = sideTest(wi, wo, dg); // dot(eye,ng)/dot(light,ng)
        SWCSpectrumP f = blendFEval(md, c.d, c.s, aAbs, lightL, eyeL);
        f = f * modeJacobian(mode, st);
        // BRDF wrong-side (st <= 0) evaluates to zero.
        f = select(st > FloatP(0.f), f, SWCSpectrumP(0.f));
        f = applyEnergyCap(f, m_energyCap, MaskP(true), false);

        enoki::masked(out->f, active) = f;
        // Mixture solid angle densities for MIS (forward pdf(wi|wo), reverse
        // pdf(wo|wi)).
        enoki::masked(out->pdf, active) = blendPdf(md, eyeL, lightL);
        enoki::masked(out->pdfRev, active) = blendPdf(md, lightL, eyeL);
    }

    std::shared_ptr<Material> GlossyMaterial::CreateMaterial(
        const PluginContext &ctx)
    {
        auto Kd = getColorTex(ctx, "Kd", RGBColor(1.f));
        auto Ks = getColorTex(ctx, "Ks", RGBColor(1.f));
        auto Ka = getColorTex(ctx, "Ka", RGBColor(0.f));
        auto index = getFloatTex(ctx, "index", 0.f);
        auto depth = getFloatTex(ctx, "d", 0.f);
        auto nu = getFloatTex(ctx, "uroughness", 0.1f);
        auto nv = getFloatTex(ctx, "vroughness", 0.1f);
        auto bumpMap = getBumpTex(ctx);
        // Biased per bounce throughput cap (0 = off). Optional firefly guard.
        const float energyCap =
            ctx.Params().FindOneFloat("energycap", 0.f);

        return std::make_shared<GlossyMaterial>(
            std::move(Kd), std::move(Ks), std::move(Ka), std::move(index),
            std::move(depth), std::move(nu), std::move(nv),
            std::move(bumpMap), energyCap);
    }

    // Legacy names "glossy_lossy" "substrate" and "plastic".
    LUX2_REGISTER_MATERIAL(GlossyMaterial, "glossy_lossy");
    LUX2_REGISTER_MATERIAL(GlossyMaterial, "substrate");
    LUX2_REGISTER_MATERIAL(GlossyMaterial, "plastic");

} // namespace lux2
