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

#include "materials/shinymetal.h"

#include "core/bsdf_util.h"
#include "core/color/schlick_distribution.h"
#include "core/dynload.h"
#include "core/fresnel.h"
#include "core/material_util.h"
#include "core/math/math.h"
#include "core/paramset.h"
#include "core/register.h"

#include <enoki/array.h>

namespace lux2
{

    namespace
    {
        // Legacy BSDF WorldToLocal/LocalToWorld in (sn, tn, nn).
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

        // Roughness -> Schlick parameters (legacy ShinyMetal::GetBSDF).
        inline void schlickParams(const DifferentialGeometryP &dg,
                                  const SpectrumWavelengthsP &sw, MaskP active,
                                  const std::shared_ptr<FloatTexture> &nu,
                                  const std::shared_ptr<FloatTexture> &nv,
                                  FloatP *roughness, FloatP *anisotropy)
        {
            const FloatP u = nu->Evaluate(dg, sw, active);
            const FloatP v = nv->Evaluate(dg, sw, active);
            const FloatP u2 = sqr(u);
            const FloatP v2 = sqr(v);
            *roughness = u * v;
            // anisotropy = u2 < v2 ? 1 - u2/v2 : v2/u2 - 1, always >= 0.
            // Guard the divide because legacy degenerate u == v == 0 would
            // divide by zero.
            const FloatP a =
                select(u2 < v2, FloatP(1.f) - u2 / max(v2, EPS_DENOM),
                       v2 / max(u2, EPS_DENOM) - FloatP(1.f));
            *anisotropy = max(a, FloatP(0.f));
        }

        // Conductor Fresnel from a reflectance color via the legacy
        // FresnelApproxEta/K auto mapping.
        inline FresnelGeneralP conductorFresnel(const SWCSpectrumP &R)
        {
            FresnelGeneralP fg;
            fg.eta = FresnelApproxEta(R);
            fg.k = FresnelApproxK(R);
            fg.model = FresnelModel::Auto;
            return fg;
        }
    } // namespace

    void ShinyMetalMaterial::SampleF(const SpectrumWavelengthsP &sw,
                                     const Vector3fP &wo,
                                     const DifferentialGeometryP &dg,
                                     const FloatP &u0, const FloatP &u1,
                                     const FloatP &u2, BSDFSampleP *sample,
                                     TransportMode mode, uint32_t typeMask,
                                     MaskP active) const
    {
        if (none(active))
            return;

        FloatP roughness, anisotropy;
        schlickParams(dg, sw, active, m_nu, m_nv, &roughness, &anisotropy);
        const SchlickDistribution md(roughness, anisotropy);
        const Frame fr = makeFrame(dg);
        const Vector3fP woL = fr.toLocal(wo);

        // The specular lobe (SpecularReflection) inherits
        // SimpleSpecularReflection::Weight() == F.Filter(sw), i.e. the Kr
        // conductor Fresnel at CosTheta(wo).
        const FloatP cosiL = woL.z();
        const FresnelGeneralP fgSp =
            conductorFresnel(min(m_Kr->Evaluate(dg, sw, active), FloatP(1.f)));
        const FloatP Fsp = FresnelGeneralEvaluate(fgSp, cosiL);

        const bool mfIn =
            (typeMask & uint32_t(BSDFType::GlossyReflection)) != 0u;
        const bool spIn =
            (typeMask & uint32_t(BSDFType::SpecularReflection)) != 0u;
        const FloatP wMf = mfIn ? FloatP(1.f) : FloatP(0.f);
        const FloatP wSp = spIn ? Fsp : FloatP(0.f);
        const FloatP total = wMf + wSp;
        const MaskP selOk = total > FloatP(0.f);

        // u2 *= totalWeight, scan in add order (microfacet first), first
        // positive weight picked. P(microfacet) == wMf / total.
        const MaskP pickMf =
            selOk && (((u2 * total) < wMf) || !(wSp > FloatP(0.f)));
        const FloatP w = select(pickMf, wMf, wSp) / max(total, EPS_DENOM);

        // MicrofacetReflection lobe (R == 1): SampleH then reflect about wh.
        Vector3fP whL;
        FloatP d, mfPdf;
        md.SampleH(u0, u1, &whL, &d, &mfPdf);
        enoki::masked(whL, whL.z() < FloatP(0.f)) = -whL;
        const Vector3fP wiMfL = whL * (FloatP(2.f) * dot(woL, whL)) - woL;
        const MaskP sameHemi = woL.z() * wiMfL.z() > FloatP(0.f);
        const FloatP cosThetaH = dot(woL, whL);
        const FloatP G = md.G(woL, wiMfL, whL);
        const FloatP factor = d * abs(cosThetaH) / max(mfPdf, EPS_DENOM) * G;
        const FresnelGeneralP fgMf =
            conductorFresnel(min(m_Ks->Evaluate(dg, sw, active), FloatP(1.f)));
        const FloatP Fmf = FresnelGeneralEvaluate(fgMf, cosThetaH);
        // reverse=true (Radiance) divides by |wo.z|; reverse=false by |wi.z|.
        FloatP fMf = mode == TransportMode::Radiance
                         ? factor / max(abs(woL.z()), EPS_DENOM) * Fmf
                         : factor / max(abs(wiMfL.z()), EPS_DENOM) * Fmf;
        const FloatP mfPdfOut =
            mfPdf / (FloatP(4.f) * max(abs(cosThetaH), EPS_DENOM));

        // SpecularReflection lobe (R == 1, FresnelGeneral from Kr): perfect
        // reflection wi = 2(n . wo)n - wo in the local frame.
        const Vector3fP nn(0.f, 0.f, 1.f);
        const Vector3fP wiSpL =
            fmadd(nn, FloatP(2.f) * cosiL, woL * (-FloatP(1.f)));
        SWCSpectrumP fSp = Fsp;
        const FloatP film = m_film->Evaluate(dg, sw, active);
        const FloatP filmindex = m_filmindex->Evaluate(dg, sw, active);
        const MaskP hasFilm = film > FloatP(0.f);
        if (any(hasFilm))
        {
            const FloatP sini2 =
                max(FloatP(1.f) - cosiL * cosiL, FloatP(0.f));
            const FloatP ph = filmPhase(film, filmindex, sini2, sw.w);
            fSp = select(hasFilm, Fsp * ph, Fsp);
        }
        // Specular BxDF reports pdf == 1 at the lobe level.
        const FloatP spPdfOut = FloatP(1.f);

        // Pick the sampled direction and lobe terms.
        const Vector3fP wiL = select(pickMf, wiMfL, wiSpL);
        const Vector3fP wi = fr.toWorld(wiL);
        const SWCSpectrumP fLobe = select(pickMf, fMf, fSp);
        const FloatP pdfLobe = select(pickMf, mfPdfOut, spPdfOut);

        SWCSpectrumP f = fLobe / max(w, EPS_DENOM);
        FloatP pdf = pdfLobe * w;

        // ng side test against the geometric normal with a grazing epsilon.
        const FloatP st = sideTest(wo, wi, dg);
        const MaskP lobeOk =
            select(pickMf, sameHemi && (st > FloatP(0.f)), st > FloatP(0.f));
        const MaskP ok = active && selOk && lobeOk && (w > FloatP(0.f));

        // Legacy applies the ng Jacobian only when reverse=false (Importance).
        f = select(ok, f * modeJacobian(mode, st), SWCSpectrumP(0.f));
        f = applyEnergyCap(f, m_energyCap);
        pdf = select(ok, pdf, FloatP(0.f));

        enoki::masked(sample->wi, active) = wi;
        enoki::masked(sample->f, active) = f;
        enoki::masked(sample->pdf, active) = pdf;
        enoki::masked(sample->eta, active) = FloatP(1.f);
        enoki::masked(sample->sampledType, active) =
            select(pickMf, UInt32P(uint32_t(BSDFType::GlossyReflection)),
                   UInt32P(uint32_t(BSDFType::SpecularReflection)));
        // The specular pick is a delta; the microfacet pick is glossy.
        enoki::masked(sample->specular, active) =
            select(pickMf, MaskP(false), MaskP(true));
    }

    FloatP ShinyMetalMaterial::Pdf(const SpectrumWavelengthsP &sw,
                                   const Vector3fP &wi, const Vector3fP &wo,
                                   const DifferentialGeometryP &dg,
                                   uint32_t typeMask, TransportMode,
                                   MaskP active) const
    {
        // Legacy MultiBSDF::Pdf is the weight normalized mixture
        // (sum Pdf_i * w_i) / (sum w_i). The microfacet lobe has Weight() == 1
        // and the specular delta has Weight() == F.Filter(sw) (the Kr Fresnel,
        // identity Filter in the monochromatic regime) but Pdf() == 0.
        const bool mfIn =
            (typeMask & uint32_t(BSDFType::GlossyReflection)) != 0u;
        const bool spIn =
            (typeMask & uint32_t(BSDFType::SpecularReflection)) != 0u;
        if (!mfIn && !spIn)
            return FloatP(0.f);

        const Frame fr = makeFrame(dg);
        const Vector3fP woL = fr.toLocal(wo);
        const Vector3fP wiL = fr.toLocal(wi);
        Vector3fP whL = wiL + woL;
        const FloatP len2 = dot(whL, whL);
        const MaskP valid = active && (len2 > FloatP(0.f));
        enoki::masked(whL, valid) = whL * rsqrt(max(len2, EPS_DENOM));
        enoki::masked(whL, whL.z() < FloatP(0.f)) = -whL;

        FloatP mfPdf = FloatP(0.f);
        if (mfIn)
        {
            FloatP roughness, anisotropy;
            schlickParams(dg, sw, active, m_nu, m_nv, &roughness, &anisotropy);
            const SchlickDistribution md(roughness, anisotropy);
            mfPdf = md.Pdf(whL) /
                    (FloatP(4.f) * max(abs(dot(woL, whL)), EPS_DENOM));
            mfPdf = select(valid, mfPdf, FloatP(0.f));
        }
        // Specular weight enters the denominator only (its Pdf is 0).
        const FloatP wSp =
            spIn ? FresnelGeneralEvaluate(
                       conductorFresnel(min(m_Kr->Evaluate(dg, sw, active),
                                            FloatP(1.f))),
                       woL.z())
                 : FloatP(0.f);
        const FloatP total = (mfIn ? FloatP(1.f) : FloatP(0.f)) + max(wSp, FloatP(0.f));
        return mfPdf / max(total, EPS_DENOM);
    }

    void ShinyMetalMaterial::Eval(const SpectrumWavelengthsP &sw,
                                  const Vector3fP &wi, const Vector3fP &wo,
                                  const DifferentialGeometryP &dg,
                                  TransportMode mode, BSDFEvalP *out,
                                  uint32_t typeMask, MaskP active) const
    {
        if (none(active))
            return;

        // Legacy NEE calls MultiBSDF::F(sw, woW=light, wiW=eye, reverse=true)
        // which sums the lobe F()s. SpecularReflection::F is empty so only the
        // microfacet lobe contributes; its f carries |cos(light)|.
        const bool mfIn =
            (typeMask & uint32_t(BSDFType::GlossyReflection)) != 0u;
        const bool spIn =
            (typeMask & uint32_t(BSDFType::SpecularReflection)) != 0u;

        FloatP roughness, anisotropy;
        schlickParams(dg, sw, active, m_nu, m_nv, &roughness, &anisotropy);
        const SchlickDistribution md(roughness, anisotropy);
        const Frame fr = makeFrame(dg);
        const Vector3fP lightL = fr.toLocal(wi);
        const Vector3fP eyeL = fr.toLocal(wo);

        const FloatP cosO = abs(lightL.z()); // |CosTheta(wo=light)|
        const FloatP cosI = abs(eyeL.z());   // |CosTheta(wi=eye)|
        Vector3fP whL = lightL + eyeL;
        const FloatP len2 = dot(whL, whL);
        const MaskP valid = active && (len2 > FloatP(0.f)) &&
                            (cosO > FloatP(0.f)) && (cosI > FloatP(0.f));
        enoki::masked(whL, valid) = whL * rsqrt(max(len2, EPS_DENOM));
        enoki::masked(whL, whL.z() < FloatP(0.f)) = -whL; // oneSided == false

        const FloatP cosThetaH = dot(eyeL, whL);
        const FresnelGeneralP fgMf =
            conductorFresnel(min(m_Ks->Evaluate(dg, sw, active), FloatP(1.f)));
        const FloatP Fmf = FresnelGeneralEvaluate(fgMf, cosThetaH);

        SWCSpectrumP f = md.D(whL) * md.G(lightL, eyeL, whL) /
                         (FloatP(4.f) * max(cosI, EPS_DENOM)) * Fmf;
        if (!mfIn)
            f = SWCSpectrumP(0.f);

        // Legacy MultiBSDF::F side test dot(wiW=eye, ng)/Dot(woW=light, ng);
        // st < 0 rejects the BRDF, st == 0 rejects everything.
        const FloatP st = sideTest(wi, wo, dg);
        const MaskP ok = valid && (st > FloatP(0.f));
        f = select(ok, f * modeJacobian(mode, st), SWCSpectrumP(0.f));
        // Relative mode is SampleF-only; Eval keeps absolute-only.
        f = applyEnergyCap(f, m_energyCap, MaskP(true), false);

        enoki::masked(out->f, active) = f;
        // Mixture solid angle densities for MIS (MultiBSDF::Pdf).
        const FresnelGeneralP fgSp =
            conductorFresnel(min(m_Kr->Evaluate(dg, sw, active), FloatP(1.f)));
        const FloatP wSpEye = spIn ? FresnelGeneralEvaluate(fgSp, eyeL.z())
                                   : FloatP(0.f);
        const FloatP wSpLight = spIn ? FresnelGeneralEvaluate(fgSp, lightL.z())
                                     : FloatP(0.f);
        const FloatP fwd =
            md.Pdf(whL) / (FloatP(4.f) * max(abs(dot(eyeL, whL)), EPS_DENOM));
        const FloatP rev =
            md.Pdf(whL) / (FloatP(4.f) * max(abs(dot(lightL, whL)), EPS_DENOM));
        enoki::masked(out->pdf, active) =
            select(valid && mfIn,
                   fwd / max((mfIn ? FloatP(1.f) : FloatP(0.f)) +
                                 max(wSpEye, FloatP(0.f)),
                             EPS_DENOM),
                   FloatP(0.f));
        enoki::masked(out->pdfRev, active) =
            select(valid && mfIn,
                   rev / max((mfIn ? FloatP(1.f) : FloatP(0.f)) +
                                 max(wSpLight, FloatP(0.f)),
                             EPS_DENOM),
                   FloatP(0.f));
    }

    std::shared_ptr<Material> ShinyMetalMaterial::CreateMaterial(
        const PluginContext &ctx)
    {
        auto Kr = getColorTex(ctx, "Kr", RGBColor(1.f));
        auto Ks = getColorTex(ctx, "Ks", RGBColor(1.f));
        auto nu = getFloatTex(ctx, "uroughness", 0.1f);
        auto nv = getFloatTex(ctx, "vroughness", 0.1f);
        // Thin film thickness in nanometers.
        auto film = getFloatTex(ctx, "film", 0.f);
        // Thin film index of refraction.
        auto filmindex = getFloatTex(ctx, "filmindex", 1.5f);
        auto bumpMap = getBumpTex(ctx);
        // Biased per bounce throughput cap (0 = off). Optional firefly guard.
        const float energyCap = ctx.Params().FindOneFloat("energycap", 0.f);

        return std::make_shared<ShinyMetalMaterial>(
            std::move(Kr), std::move(Ks), std::move(nu), std::move(nv),
            std::move(film), std::move(filmindex), std::move(bumpMap), energyCap);
    }

    LUX2_REGISTER_MATERIAL(ShinyMetalMaterial, "shinymetal");

} // namespace lux2
