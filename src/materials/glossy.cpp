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
#include "core/orennayar_util.h"
#include "core/register.h"
#include "core/sampling.h"

#include <enoki/array.h>

namespace lux2
{

    namespace
    {
        // Microfacet runs in WorldToLocal/LocalToWorld in (sn, tn, nn) frame.
        struct Frame
        {
            Vector3fP sn, tn, nn;
            Vector3fP toLocal(const Vector3fP &w) const
            {
                return Vector3fP(dot(w, sn), dot(w, tn), dot(w, nn));
            }
            Vector3fP toWorld(const Vector3fP &v) const
            {
                return fmadd(sn, v.x(), fmadd(tn, v.y(), nn * v.z()));
            }
        };

        inline Frame makeFrame(const DifferentialGeometryP &dg)
        {
            return {Vector3fP(dg.dp_ds.x(), dg.dp_ds.y(), dg.dp_ds.z()),
                    Vector3fP(dg.dp_dt.x(), dg.dp_dt.y(), dg.dp_dt.z()),
                    Vector3fP(dg.n.x(), dg.n.y(), dg.n.z())};
        }

        // Local frame unit normal (z axis) for the shared Oren-Nayar helper.
        inline Normal3fP localN() { return Normal3fP(0.f, 0.f, 1.f); }

        // Coefficient resolution (plus lordcrc clamps).
        struct Coeffs
        {
            SWCSpectrumP d, s, a; // diffuse, index modulated spec, absorption
            FloatP roughness, anisotropy, depth;
            OrenNayarCoeffs on;
        };

        inline Coeffs evaluateCoeffs(const DifferentialGeometryP &dg,
                                     const SpectrumWavelengthsP &sw, MaskP active,
                                     const std::shared_ptr<ColorTexture> &Kd,
                                     const std::shared_ptr<ColorTexture> &Ks,
                                     const std::shared_ptr<ColorTexture> &Ka,
                                     const std::shared_ptr<FloatTexture> &index,
                                     const std::shared_ptr<FloatTexture> &depth,
                                     const std::shared_ptr<FloatTexture> &nu,
                                     const std::shared_ptr<FloatTexture> &nv,
                                     const std::shared_ptr<FloatTexture> &sigma)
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

            // glossy2 clamps roughness to [1e-6, 1] (Schlick handles small r).
            const FloatP u =
                clamp(nu->Evaluate(dg, sw, active), FloatP(1e-6f), FloatP(1.f));
            const FloatP v =
                clamp(nv->Evaluate(dg, sw, active), FloatP(1e-6f), FloatP(1.f));
            const FloatP u2 = sqr(u), v2 = sqr(v);
            c.roughness = u * v;
            const FloatP an =
                select(u2 < v2, FloatP(1.f) - u2 / max(v2, EPS_DENOM),
                       v2 / max(u2, EPS_DENOM) - FloatP(1.f));
            c.anisotropy = max(an, FloatP(0.f));

            c.depth = depth->Evaluate(dg, sw, active);
            c.on = orenNayarCoeffs(sigma->Evaluate(dg, sw, active));
            return c;
        }

        // FresnelSlick::Evaluate: r0 + (1 - r0) * (1 - cosi)^5.
        inline SWCSpectrumP slick(const SWCSpectrumP &r0, const FloatP &cosi)
        {
            const FloatP g = sqr(sqr(max(FloatP(1.f) - cosi, FloatP(0.f)))) *
                             max(FloatP(1.f) - cosi, FloatP(0.f));
            return r0 + (FloatP(1.f) - r0) * g;
        }

        // SchlickBSDF::CoatingWeight: 0.5 * (1 + S(|wo.z|)) on the front side
        // only.
        inline FloatP coatingWeight(const SWCSpectrumP &r0, const FloatP &woZ)
        {
            return select(woZ > FloatP(0.f),
                          FloatP(0.5f) * (FloatP(1.f) + slick(r0, abs(woZ))),
                          FloatP(0.f));
        }

        // SchlickBSDF::CoatingAbsorption: exp(-alpha * depth * (cosi+coso) /
        // (cosi*coso)) when depth > 0, else 1.
        inline SWCSpectrumP coatingAbsorption(const SWCSpectrumP &alpha,
                                              const FloatP &depth,
                                              const FloatP &cosi,
                                              const FloatP &coso)
        {
            const FloatP den = max(cosi * coso, EPS_DENOM);
            const FloatP df = depth * (cosi + coso) / den;
            return select(depth > FloatP(0.f), exp(alpha * (-df)),
                          SWCSpectrumP(1.f));
        }

        // SchlickBSDF::CoatingF evaluated at local (a, b).
        inline SWCSpectrumP coatingFEval(const SchlickDistribution &md,
                                         const SWCSpectrumP &r0, bool multibounce,
                                         const Vector3fP &a, const Vector3fP &b)
        {
            const FloatP coso = abs(a.z()), cosi = abs(b.z());
            Vector3fP wh = a + b;
            const FloatP len2 = dot(wh, wh);
            const MaskP valid = (a.z() > FloatP(0.f)) && (b.z() > FloatP(0.f)) &&
                                (len2 > FloatP(0.f));
            enoki::masked(wh, valid) = wh * rsqrt(max(len2, EPS_DENOM));

            const FloatP u = abs(dot(b, wh));
            const FloatP G = md.G(a, b, wh);
            const FloatP mb = multibounce
                                  ? coso * clamp((FloatP(1.f) - G) /
                                                     max(FloatP(4.f) * cosi *
                                                             coso,
                                                         EPS_DENOM),
                                                 FloatP(0.f), FloatP(1.f))
                                  : FloatP(0.f);
            const FloatP factor =
                md.D(wh) * G / max(FloatP(4.f) * cosi, EPS_DENOM) + mb;
            return select(valid, factor * slick(r0, u), SWCSpectrumP(0.f));
        }

        // SchlickBSDF::CoatingPdf: D(wh) / (4 |dot(a, wh)|) on the front side.
        inline FloatP coatingPdfEval(const SchlickDistribution &md,
                                     const Vector3fP &a, const Vector3fP &b)
        {
            Vector3fP wh = a + b;
            const FloatP len2 = dot(wh, wh);
            const MaskP valid = (a.z() > FloatP(0.f)) && (b.z() > FloatP(0.f)) &&
                                (len2 > FloatP(0.f));
            enoki::masked(wh, valid) = wh * rsqrt(max(len2, EPS_DENOM));
            const FloatP pdf =
                md.Pdf(wh) / (FloatP(4.f) * max(abs(dot(a, wh)), EPS_DENOM));
            return select(valid, pdf, FloatP(0.f));
        }

        // Diffuse base F (Lambertian/OrenNayar): INVPI * |a.z| * on * d.
        inline SWCSpectrumP baseFEval(const OrenNayarCoeffs &on,
                                      const SWCSpectrumP &d,
                                      const Vector3fP &a, const Vector3fP &b)
        {
            const MaskP sameHemi = a.z() * b.z() > FloatP(0.f);
            const FloatP t = orenNayarTerm(on, a, b, localN());
            return select(sameHemi, INVPI * abs(a.z()) * t * d,
                          SWCSpectrumP(0.f));
        }

        // Diffuse base solid angle density: sameHemi ? |b.z| * INVPI : 0.
        inline FloatP basePdfEval(const Vector3fP &a, const Vector3fP &b)
        {
            return select(a.z() * b.z() > FloatP(0.f), abs(b.z()) * INVPI,
                          FloatP(0.f));
        }
    } // namespace

    void GlossyMaterial::SampleF(const SpectrumWavelengthsP &sw,
                                 const Vector3fP &wo,
                                 const DifferentialGeometryP &dg,
                                 const FloatP &u0, const FloatP &u1,
                                 const FloatP &u3, BSDFSampleP *sample,
                                 TransportMode mode, uint32_t typeMask,
                                 MaskP active) const
    {
        if (none(active))
            return;

        const Coeffs c = evaluateCoeffs(dg, sw, active, m_Kd, m_Ks, m_Ka, m_index,
                                        m_depth, m_nu, m_nv, m_sigma);
        const SchlickDistribution md(c.roughness, c.anisotropy);
        const Frame fr = makeFrame(dg);
        const Vector3fP woL = fr.toLocal(wo);

        // Component weights (SchlickBSDF).
        FloatP wCoating = coatingWeight(c.s, woL.z());
        FloatP wBase = FloatP(1.f) - wCoating;
        if ((typeMask & uint32_t(BSDFType::GlossyReflection)) == 0u)
            wCoating = FloatP(0.f);
        if ((typeMask & uint32_t(BSDFType::DiffuseReflection)) == 0u)
            wBase = FloatP(0.f);
        const FloatP total = wCoating + wBase;
        const MaskP selOk = total > FloatP(0.f);

        // u3 scaled by total, scan base first (SchlickBSDF samples base when
        // u3 < wBase). Falls back to coating when base weight is zero.
        const MaskP pickBase =
            selOk && (((u3 * total) < wBase) || !(wCoating > FloatP(0.f)));

        // Base (Lambertian/OrenNayar) cosine sample about local z.
        FloatP px, py;
        concentricSampleDisk(u0, u1, &px, &py);
        Vector3fP wiBaseL(px, py,
                          sqrt(max(FloatP(1.f) - px * px - py * py,
                                   FloatP(0.f))));
        enoki::masked(wiBaseL, woL.z() < FloatP(0.f)) =
            Vector3fP(wiBaseL.x(), wiBaseL.y(), -wiBaseL.z());
        const MaskP sameHemiBase = woL.z() * wiBaseL.z() > FloatP(0.f);

        // Matte style diffuse (Radiance: on*d; Importance folds
        // |cosO/cosI| then the ng Jacobian).
        const FloatP onB = orenNayarTerm(c.on, woL, wiBaseL, localN());
        SWCSpectrumP baseSampled = onB * c.d;
        if (mode == TransportMode::Importance)
            baseSampled =
                baseSampled * abs(woL.z() / max(abs(wiBaseL.z()), EPS_DENOM));
        const FloatP basePdf = abs(wiBaseL.z()) * INVPI;

        // Coating (Schlick microfacet) sample.
        Vector3fP whL, dummy;
        FloatP dSpec, specPdf;
        md.SampleH(u0, u1, &whL, &dSpec, &specPdf);
        const FloatP cosWH = dot(woL, whL);
        const Vector3fP wiCoatL = whL * (FloatP(2.f) * cosWH) - woL;
        const FloatP coatPdf = specPdf / (FloatP(4.f) * cosWH);
        const FloatP cosO = abs(woL.z()), cosI = abs(wiCoatL.z());
        const FloatP Gc = md.G(woL, wiCoatL, whL);
        // Radiance (reverse) divides by |wo.z|, Importance by |wi.z|.
        const FloatP denom =
            mode == TransportMode::Radiance ? cosO : cosI;
        const FloatP other = mode == TransportMode::Radiance ? cosI : cosO;
        const FloatP mb =
            m_multibounce
                ? other * clamp((FloatP(1.f) - Gc) / max(FloatP(4.f) * denom * other, EPS_DENOM), FloatP(0.f), FloatP(1.f)) /
                      max(coatPdf, EPS_DENOM)
                : FloatP(0.f);
        SWCSpectrumP coatSampled = slick(c.s, cosWH) *
                                   (dSpec / max(coatPdf, EPS_DENOM) * Gc /
                                        max(FloatP(4.f) * denom, EPS_DENOM) +
                                    mb);

        // Sampled direction and per-lobe terms after the pick.
        const Vector3fP wiL = select(pickBase, wiBaseL, wiCoatL);
        const Vector3fP wi = fr.toWorld(wiL);

        SWCSpectrumP coatingF =
            select(pickBase, coatingFEval(md, c.s, m_multibounce, woL, wiL),
                   coatSampled * coatPdf);
        SWCSpectrumP baseF =
            select(pickBase, baseSampled * basePdf,
                   baseFEval(c.on, c.d, woL, wiL));
        FloatP coatingPdf =
            select(pickBase, coatingPdfEval(md, woL, wiL), coatPdf);
        FloatP basePdfMix =
            select(pickBase, basePdf, basePdfEval(woL, wiL));

        // Absorption through the coating.
        const SWCSpectrumP aAbs =
            coatingAbsorption(c.a, c.depth, abs(wiL.z()), cosO);

        // ng side test (world). st > 0 reflection, st < 0 transmission,
        // st == 0 rejects.
        const FloatP st = sideTest(wo, wi, dg);
        const MaskP frontView = dot(wo, dg.ng) > FloatP(0.f);

        // Reflection blend (front view): coating + filtered base; back view:
        // base only. Transmission: filtered base only (BRDF base -> 0).
        Vector3fP hR = woL + wiL;
        hR = hR * rsqrt(max(dot(hR, hR), EPS_DENOM));
        const SWCSpectrumP Sr = slick(c.s, abs(dot(wiL, hR)));
        if (mode == TransportMode::Importance)
            coatingF = coatingF * abs(st); // top layer only (reverse=false)
        const SWCSpectrumP fRefl =
            select(frontView, coatingF + aAbs * (FloatP(1.f) - Sr) * baseF,
                   baseF);

        Vector3fP hT(woL.x() + wiL.x(), woL.y() + wiL.y(), woL.z() - wiL.z());
        hT = hT * rsqrt(max(dot(hT, hT), EPS_DENOM));
        const SWCSpectrumP St = slick(c.s, abs(dot(woL, hT)));
        const SWCSpectrumP fTrans =
            aAbs * sqrt(max(FloatP(1.f) - St, FloatP(0.f))) * baseF;

        SWCSpectrumP f = select(st > FloatP(0.f), fRefl,
                                select(st < FloatP(0.f), fTrans,
                                       SWCSpectrumP(0.f)));

        const FloatP pdf = coatingPdf * wCoating + basePdfMix * wBase;
        f = f / max(pdf, EPS_DENOM);

        // Chosen branch must succeed and st != 0.
        const MaskP baseOk = sameHemiBase && (st > FloatP(0.f));
        const MaskP coatOk = (woL.z() > FloatP(0.f)) &&
                             (wiCoatL.z() > FloatP(0.f)) && (coatPdf > FloatP(0.f));
        const MaskP branchOk = select(pickBase, baseOk, coatOk);
        const MaskP ok = active && selOk && branchOk && (st != FloatP(0.f)) &&
                         (pdf > FloatP(0.f));
        f = select(ok, f, SWCSpectrumP(0.f));

        enoki::masked(sample->wi, active) = wi;
        enoki::masked(sample->f, active) = f;
        enoki::masked(sample->pdf, active) = select(ok, pdf, FloatP(0.f));
        enoki::masked(sample->eta, active) = FloatP(1.f);
        enoki::masked(sample->sampledType, active) =
            select(pickBase, UInt32P(uint32_t(BSDFType::DiffuseReflection)),
                   UInt32P(uint32_t(BSDFType::GlossyReflection)));
        enoki::masked(sample->specular, active) = MaskP(false);
    }

    FloatP GlossyMaterial::Pdf(const SpectrumWavelengthsP &sw,
                               const Vector3fP &wi, const Vector3fP &wo,
                               const DifferentialGeometryP &dg, uint32_t,
                               TransportMode, MaskP active) const
    {
        // Mixture density wBase * diffuse + wCoating * Schlick (SchlickBSDF::Pdf).
        const Coeffs c = evaluateCoeffs(dg, sw, active, m_Kd, m_Ks, m_Ka, m_index,
                                        m_depth, m_nu, m_nv, m_sigma);
        const SchlickDistribution md(c.roughness, c.anisotropy);
        const Frame fr = makeFrame(dg);
        const Vector3fP woL = fr.toLocal(wo), wiL = fr.toLocal(wi);

        const FloatP wCoating = coatingWeight(c.s, woL.z());
        const FloatP wBase = FloatP(1.f) - wCoating;
        return wBase * basePdfEval(woL, wiL) +
               wCoating * coatingPdfEval(md, woL, wiL);
    }

    void GlossyMaterial::Eval(const SpectrumWavelengthsP &sw,
                              const Vector3fP &wi, const Vector3fP &wo,
                              const DifferentialGeometryP &dg, TransportMode mode,
                              BSDFEvalP *out, MaskP active) const
    {
        if (none(active))
            return;

        // Legacy NEE calls SchlickBSDF::F(sw, woW=light, wiW=eye, reverse=true).
        // Mapping: legacy wo <-> lux2 wi (light), legacy wi <-> lux2 wo (eye).
        const Coeffs c = evaluateCoeffs(dg, sw, active, m_Kd, m_Ks, m_Ka, m_index,
                                        m_depth, m_nu, m_nv, m_sigma);
        const SchlickDistribution md(c.roughness, c.anisotropy);
        const Frame fr = makeFrame(dg);
        const Vector3fP lightL = fr.toLocal(wi), eyeL = fr.toLocal(wo);

        const SWCSpectrumP aAbs =
            coatingAbsorption(c.a, c.depth, abs(eyeL.z()), abs(lightL.z()));

        const FloatP st = sideTest(wi, wo, dg); // dot(eye,ng)/dot(light,ng)
        const MaskP frontLight = lightL.z() > FloatP(0.f);

        // Reflection coating + filtered base (front-lit), base only otherwise.
        SWCSpectrumP coatingF = coatingFEval(md, c.s, m_multibounce, lightL, eyeL);
        if (mode == TransportMode::Importance)
            coatingF = coatingF * abs(st);
        const SWCSpectrumP baseF = baseFEval(c.on, c.d, lightL, eyeL) *
                                   modeJacobian(mode, st);
        Vector3fP hR = lightL + eyeL;
        hR = hR * rsqrt(max(dot(hR, hR), EPS_DENOM));
        const SWCSpectrumP Sr = slick(c.s, abs(dot(eyeL, hR)));
        const SWCSpectrumP fRefl =
            select(frontLight, coatingF + aAbs * (FloatP(1.f) - Sr) * baseF,
                   baseF);

        // Transmission filtered base only; the BRDF base F is zero here.
        Vector3fP hT(lightL.x() + eyeL.x(), lightL.y() + eyeL.y(),
                     lightL.z() - eyeL.z());
        hT = hT * rsqrt(max(dot(hT, hT), EPS_DENOM));
        const SWCSpectrumP St = slick(c.s, abs(dot(lightL, hT)));
        const SWCSpectrumP fTrans =
            aAbs * sqrt(max(FloatP(1.f) - St, FloatP(0.f))) * baseF;

        SWCSpectrumP f = select(st > FloatP(0.f), fRefl,
                                select(st < FloatP(0.f), fTrans,
                                       SWCSpectrumP(0.f)));
        enoki::masked(out->f, active) = f;

        // Mixture solid angle densities for MIS (forward pdf(wi|wo), reverse
        // pdf(wo|wi)); weights taken from the reference direction each way.
        const FloatP wCoatEye = coatingWeight(c.s, eyeL.z());
        const FloatP wCoatLight = coatingWeight(c.s, lightL.z());
        const FloatP fwd = (FloatP(1.f) - wCoatEye) * basePdfEval(eyeL, lightL) +
                           wCoatEye * coatingPdfEval(md, eyeL, lightL);
        const FloatP rev =
            (FloatP(1.f) - wCoatLight) * basePdfEval(lightL, eyeL) +
            wCoatLight * coatingPdfEval(md, lightL, eyeL);
        enoki::masked(out->pdf, active) = fwd;
        enoki::masked(out->pdfRev, active) = rev;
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
        auto sigma = getFloatTex(ctx, "sigma", 0.f);
        const bool mb = ctx.Params().FindOneBool("multibounce", false);

        return std::make_shared<GlossyMaterial>(
            std::move(Kd), std::move(Ks), std::move(Ka), std::move(index),
            std::move(depth), std::move(nu), std::move(nv), std::move(sigma), mb);
    }

    // Aliased to the legacy lossy names "glossy_lossy" and "substrate".
    LUX2_REGISTER_MATERIAL(GlossyMaterial, "glossy");
    LUX2_REGISTER_MATERIAL(GlossyMaterial, "glossy_lossy");
    LUX2_REGISTER_MATERIAL(GlossyMaterial, "substrate");

} // namespace lux2
