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

#include "materials/roughglass.h"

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

        // Roughness -> Schlick parameters with the legacy [6e-3, 1] clamp.
        inline void schlickParams(const DifferentialGeometryP &dg,
                                  const SpectrumWavelengthsP &sw, MaskP active,
                                  const std::shared_ptr<FloatTexture> &nu,
                                  const std::shared_ptr<FloatTexture> &nv,
                                  FloatP *roughness, FloatP *anisotropy)
        {
            const FloatP u =
                clamp(nu->Evaluate(dg, sw, active), FloatP(6e-3f), FloatP(1.f));
            const FloatP v =
                clamp(nv->Evaluate(dg, sw, active), FloatP(6e-3f), FloatP(1.f));
            const FloatP u2 = sqr(u);
            const FloatP v2 = sqr(v);
            *roughness = u * v;
            // anisotropy = u2 < v2 ? 1 - u2/v2 : v2/u2 - 1, always >= 0.
            const FloatP a =
                select(u2 < v2, FloatP(1.f) - u2 / max(v2, EPS_DENOM),
                       v2 / max(u2, EPS_DENOM) - FloatP(1.f));
            *anisotropy = max(a, FloatP(0.f));
        }
    } // namespace

    void RoughGlassMaterial::SampleF(const SpectrumWavelengthsP &sw,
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

        const SWCSpectrumP R = min(m_Kr->Evaluate(dg, sw, active), FloatP(1.f));
        const SWCSpectrumP T = min(m_Kt->Evaluate(dg, sw, active), FloatP(1.f));
        const FloatP ior = cauchyIor(m_index->Evaluate(dg, sw, active),
                                     m_cauchyb->Evaluate(dg, sw, active), sw.w);

        // Both lobes report Weight() == 1 so selection is a flat 50/50.
        const bool reflIn =
            (typeMask & uint32_t(BSDFType::GlossyReflection)) != 0u;
        const bool tranIn =
            (typeMask & uint32_t(BSDFType::GlossyTransmission)) != 0u;
        const FloatP wR = reflIn ? FloatP(1.f) : FloatP(0.f);
        const FloatP wT = tranIn ? FloatP(1.f) : FloatP(0.f);
        const FloatP total = wR + wT;
        const MaskP selOk = total > FloatP(0.f);

        // u2 *= totalWeight, scan in add order (reflection first), first
        // positive weight wins.
        const MaskP pickR =
            selOk && (((u2 * total) < wR) || !(wT > FloatP(0.f)));
        const FloatP w = select(pickR, wR, wT) / max(total, EPS_DENOM);

        // Shared half vector sample.
        Vector3fP whL;
        FloatP d, pdfH;
        md.SampleH(u0, u1, &whL, &d, &pdfH);
        enoki::masked(whL, whL.z() < FloatP(0.f)) = -whL;

        // Reflection lobe where wi = 2(wo.wh)wh - wo.
        const FloatP cosThetaOH_R = dot(woL, whL);
        const Vector3fP wiRL = whL * (FloatP(2.f) * cosThetaOH_R) - woL;
        const MaskP sameHemiR = woL.z() * wiRL.z() > FloatP(0.f);
        const FloatP G_R = md.G(woL, wiRL, whL);
        const FloatP FR = cauchyFresnel(ior, cosThetaOH_R);
        // reverse=true (Radiance) divides by |wo.z|; reverse=false by |wi.z|.
        const FloatP denomR = mode == TransportMode::Radiance
                                  ? abs(woL.z())
                                  : abs(wiRL.z());
        SWCSpectrumP fR = d * abs(cosThetaOH_R) / max(pdfH, EPS_DENOM) * G_R /
                          max(denomR, EPS_DENOM) * (R * FR);
        const FloatP pdfR = pdfH / (FloatP(4.f) * max(abs(cosThetaOH_R), EPS_DENOM));

        // Snell refraction about wh with eta = 1/ior
        // entering, ior exiting.
        const MaskP entering = woL.z() > FloatP(0.f);
        const FloatP eta =
            select(entering, FloatP(1.f) / ior, ior);
        const FloatP cosThetaOH_T = dot(woL, whL);
        const FloatP sinThetaIH2 =
            eta * eta * max(FloatP(1.f) - cosThetaOH_T * cosThetaOH_T,
                            FloatP(0.f));
        const MaskP tir = sinThetaIH2 >= FloatP(1.f);
        const FloatP cosThetaIH =
            sqrt(max(FloatP(1.f) - sinThetaIH2, FloatP(0.f)));
        const FloatP cosT = select(entering, -cosThetaIH, cosThetaIH);
        const FloatP length = fmadd(eta, cosThetaOH_T, cosT);
        const Vector3fP wiTL = whL * length - woL * eta;
        const MaskP sameHemiT = woL.z() * wiTL.z() < FloatP(0.f);
        const FloatP G_T = md.G(woL, wiTL, whL);
        // reverse=true (Radiance) evaluates F at cosThetaIH and divides by
        // |wo.z|; reverse=false at cosThetaOH and divides by |wi.z|.
        const FloatP cosFresT =
            mode == TransportMode::Radiance ? cosT : cosThetaOH_T;
        const FloatP FT = cauchyFresnel(ior, cosFresT);
        const FloatP denomT = mode == TransportMode::Radiance
                                  ? abs(woL.z())
                                  : abs(wiTL.z());
        SWCSpectrumP fT = G_T * d * abs(cosThetaOH_T) / max(pdfH, EPS_DENOM) /
                          max(denomT, EPS_DENOM) * (T * (FloatP(1.f) - FT));
        const FloatP lengthSq = max(length * length, EPS_DENOM);
        const FloatP pdfT =
            pdfH * abs(cosT) / lengthSq;

        // Pick the sampled direction and lobe terms.
        const Vector3fP wiL = select(pickR, wiRL, wiTL);
        const Vector3fP wi = fr.toWorld(wiL);
        const SWCSpectrumP fLobe = select(pickR, fR, fT);
        const FloatP pdfLobe = select(pickR, pdfR, pdfT);

        // f *= pdf; pdf *= w; (other lobe F added, other Pdf mixed); pdf /=
        // totalWeight; f /= pdf.
        SWCSpectrumP f = fLobe / max(w, EPS_DENOM);
        FloatP pdf = pdfLobe * w;

        // ng side test against the geometric normal with a grazing epsilon.
        const FloatP st = sideTest(wo, wi, dg);
        const MaskP lobeOk =
            select(pickR, sameHemiR && (st > FloatP(0.f)),
                   sameHemiT && (st < FloatP(0.f)) && !tir);
        const MaskP ok = active && selOk && lobeOk && (w > FloatP(0.f));

        // Legacy applies the ng Jacobian only when reverse=false (Importance).
        f = select(ok, f * modeJacobian(mode, st), SWCSpectrumP(0.f));
        // Relative mode applies to the reflection lane only; transmission can
        // legitimately exceed 1 by the eta^2 radiance Jacobian.
        f = applyEnergyCap(f, m_energyCap, st > FloatP(0.f));
        pdf = select(ok, pdf, FloatP(0.f));

        enoki::masked(sample->wi, active) = wi;
        enoki::masked(sample->f, active) = f;
        enoki::masked(sample->pdf, active) = pdf;
        enoki::masked(sample->eta, active) =
            select(entering, FloatP(1.f) / ior, ior);
        enoki::masked(sample->sampledType, active) =
            select(pickR, UInt32P(uint32_t(BSDFType::GlossyReflection)),
                   UInt32P(uint32_t(BSDFType::GlossyTransmission)));
        enoki::masked(sample->specular, active) = MaskP(false);
    }

    FloatP RoughGlassMaterial::Pdf(const SpectrumWavelengthsP &sw,
                                   const Vector3fP &wi, const Vector3fP &wo,
                                   const DifferentialGeometryP &dg,
                                   uint32_t typeMask, TransportMode,
                                   MaskP active) const
    {
        // Legacy MultiBSDF::Pdf is the weight-normalized mixture.
        const bool reflIn =
            (typeMask & uint32_t(BSDFType::GlossyReflection)) != 0u;
        const bool tranIn =
            (typeMask & uint32_t(BSDFType::GlossyTransmission)) != 0u;
        if (!reflIn && !tranIn)
            return FloatP(0.f);

        FloatP roughness, anisotropy;
        schlickParams(dg, sw, active, m_nu, m_nv, &roughness, &anisotropy);
        const SchlickDistribution md(roughness, anisotropy);
        const Frame fr = makeFrame(dg);
        const Vector3fP woL = fr.toLocal(wo), wiL = fr.toLocal(wi);

        FloatP pdfSum(0.f);

        if (reflIn)
        {
            // MicrofacetReflection::Pdf: D(wh)/(4|dot(wo,wh)|), wh bisector.
            Vector3fP whL = wiL + woL;
            const FloatP len2 = dot(whL, whL);
            const MaskP valid = active && (len2 > FloatP(0.f));
            enoki::masked(whL, valid) = whL * rsqrt(max(len2, EPS_DENOM));
            enoki::masked(whL, whL.z() < FloatP(0.f)) = -whL;
            const FloatP p =
                md.Pdf(whL) / (FloatP(4.f) * max(abs(dot(woL, whL)), EPS_DENOM));
            pdfSum = select(valid, p, FloatP(0.f));
        }

        if (tranIn)
        {
            // MicrofacetTransmission::Pdf is 0 on same hemisphere; else
            // D(wh)*|cosThetaIH|/lengthSquared with wh = normalize(eta*wo+wi).
            const MaskP entering = woL.z() > FloatP(0.f);
            const FloatP ior = cauchyIor(m_index->Evaluate(dg, sw, active),
                                         m_cauchyb->Evaluate(dg, sw, active),
                                         sw.w);
            const FloatP eta = select(entering, FloatP(1.f) / ior, ior);
            Vector3fP whL = woL * eta + wiL;
            const FloatP len2 = dot(whL, whL);
            const MaskP valid =
                active && (len2 > FloatP(0.f)) && (woL.z() * wiL.z() < FloatP(0.f));
            enoki::masked(whL, valid) = whL * rsqrt(max(len2, EPS_DENOM));
            enoki::masked(whL, whL.z() < FloatP(0.f)) = -whL;
            const FloatP cosThetaIH = abs(dot(wiL, whL));
            const FloatP p = md.Pdf(whL) * cosThetaIH / max(len2, EPS_DENOM);
            pdfSum = pdfSum + select(valid, p, FloatP(0.f));
        }

        const FloatP total = (reflIn ? FloatP(1.f) : FloatP(0.f)) +
                             (tranIn ? FloatP(1.f) : FloatP(0.f));
        return pdfSum / max(total, EPS_DENOM);
    }

    void RoughGlassMaterial::Eval(const SpectrumWavelengthsP &sw,
                                  const Vector3fP &wi, const Vector3fP &wo,
                                  const DifferentialGeometryP &dg,
                                  TransportMode mode, BSDFEvalP *out,
                                  uint32_t typeMask, MaskP active) const
    {
        if (none(active))
            return;

        // Legacy NEE calls MultiBSDF::F(sw, woW=light, wiW=eye, reverse=true)
        // which sums the lobe F()s.
        const bool reflIn =
            (typeMask & uint32_t(BSDFType::GlossyReflection)) != 0u;
        const bool tranIn =
            (typeMask & uint32_t(BSDFType::GlossyTransmission)) != 0u;

        FloatP roughness, anisotropy;
        schlickParams(dg, sw, active, m_nu, m_nv, &roughness, &anisotropy);
        const SchlickDistribution md(roughness, anisotropy);
        const Frame fr = makeFrame(dg);
        const Vector3fP lightL = fr.toLocal(wi);
        const Vector3fP eyeL = fr.toLocal(wo);

        const SWCSpectrumP R = min(m_Kr->Evaluate(dg, sw, active), FloatP(1.f));
        const SWCSpectrumP T = min(m_Kt->Evaluate(dg, sw, active), FloatP(1.f));
        const FloatP ior = cauchyIor(m_index->Evaluate(dg, sw, active),
                                     m_cauchyb->Evaluate(dg, sw, active), sw.w);

        const FloatP st = sideTest(wi, wo, dg); // dot(eye,ng)/dot(light,ng)

        // Reflection F (MicrofacetReflection::F): wh bisector, f carries
        // |cos(light)| via D*G/(4|cos_eye|).
        SWCSpectrumP fRefl(0.f);
        if (reflIn)
        {
            const FloatP cosO = abs(lightL.z());
            const FloatP cosI = abs(eyeL.z());
            Vector3fP whL = lightL + eyeL;
            const FloatP len2 = dot(whL, whL);
            const MaskP valid = active && (len2 > FloatP(0.f)) &&
                                (cosO > FloatP(0.f)) && (cosI > FloatP(0.f));
            enoki::masked(whL, valid) = whL * rsqrt(max(len2, EPS_DENOM));
            enoki::masked(whL, whL.z() < FloatP(0.f)) = -whL;
            const FloatP cosThetaH = dot(eyeL, whL);
            const FloatP F = cauchyFresnel(ior, cosThetaH);
            fRefl = md.D(whL) * md.G(lightL, eyeL, whL) /
                    (FloatP(4.f) * max(cosI, EPS_DENOM)) * (R * F);
            fRefl = select(valid, fRefl, SWCSpectrumP(0.f));
        }

        // Transmission F (MicrofacetTransmission::F): wh = normalize(eta*wo+wi),
        // f carries |cos(light)| via |cosOH|*cosIH*D*G/(cosI*lengthSquared).
        SWCSpectrumP fTran(0.f);
        if (tranIn)
        {
            const MaskP entering = lightL.z() > FloatP(0.f);
            const FloatP eta = select(entering, FloatP(1.f) / ior, ior);
            Vector3fP whL = lightL * eta + eyeL;
            enoki::masked(whL, whL.z() < FloatP(0.f)) = -whL;
            const FloatP len2 = dot(whL, whL);
            const FloatP cosI = abs(eyeL.z());
            const FloatP cosThetaIH = abs(dot(eyeL, whL));
            const FloatP cosThetaOH = dot(lightL, whL);
            const MaskP valid = active && (len2 > FloatP(0.f)) &&
                                (cosI > FloatP(0.f));
            enoki::masked(whL, valid) = whL * rsqrt(max(len2, EPS_DENOM));
            const FloatP F = cauchyFresnel(ior, cosThetaOH);
            fTran = abs(cosThetaOH) * cosThetaIH * md.D(whL) *
                    md.G(lightL, eyeL, whL) /
                    (max(cosI, EPS_DENOM) * max(len2, EPS_DENOM)) *
                    (T * (FloatP(1.f) - F));
            fTran = select(valid, fTran, SWCSpectrumP(0.f));
        }

        // st > 0 reflection side, st < 0 transmission side, st == 0 rejects.
        SWCSpectrumP f = select(st > FloatP(0.f), fRefl,
                                select(st < FloatP(0.f), fTran,
                                       SWCSpectrumP(0.f)));
        // Legacy MultiBSDF::F applies |st| only when reverse=false.
        f = f * modeJacobian(mode, st);
        // Relative mode is SampleF-only; Eval keeps absolute-only.
        f = applyEnergyCap(f, m_energyCap, MaskP(true), false);
        enoki::masked(out->f, active) = f;

        // Mixture solid angle densities for MIS (MultiBSDF::Pdf).
        auto reflPdf = [&](const Vector3fP &a) {
            Vector3fP whL = eyeL + lightL;
            const FloatP len2 = dot(whL, whL);
            enoki::masked(whL, len2 > FloatP(0.f)) =
                whL * rsqrt(max(len2, EPS_DENOM));
            enoki::masked(whL, whL.z() < FloatP(0.f)) = -whL;
            return md.Pdf(whL) /
                   (FloatP(4.f) * max(abs(dot(a, whL)), EPS_DENOM));
        };
        auto tranPdf = [&](const Vector3fP &a, const Vector3fP &b) {
            const MaskP ent = a.z() > FloatP(0.f);
            const FloatP eta = select(ent, FloatP(1.f) / ior, ior);
            Vector3fP whL = a * eta + b;
            const FloatP len2 = dot(whL, whL);
            enoki::masked(whL, len2 > FloatP(0.f)) =
                whL * rsqrt(max(len2, EPS_DENOM));
            enoki::masked(whL, whL.z() < FloatP(0.f)) = -whL;
            return md.Pdf(whL) * abs(dot(b, whL)) / max(len2, EPS_DENOM);
        };

        const FloatP total = (reflIn ? FloatP(1.f) : FloatP(0.f)) +
                             (tranIn ? FloatP(1.f) : FloatP(0.f));
        FloatP fwd = FloatP(0.f), rev = FloatP(0.f);
        if (reflIn)
        {
            fwd = fwd + reflPdf(eyeL);
            rev = rev + reflPdf(lightL);
        }
        if (tranIn)
        {
            fwd = fwd + tranPdf(eyeL, lightL);
            rev = rev + tranPdf(lightL, eyeL);
        }
        enoki::masked(out->pdf, active) = fwd / max(total, EPS_DENOM);
        enoki::masked(out->pdfRev, active) = rev / max(total, EPS_DENOM);
    }

    std::shared_ptr<Material> RoughGlassMaterial::CreateMaterial(
        const PluginContext &ctx)
    {
        auto Kr = getColorTex(ctx, "Kr", RGBColor(1.f));
        auto Kt = getColorTex(ctx, "Kt", RGBColor(1.f));
        auto nu = getFloatTex(ctx, "uroughness", 0.001f);
        auto nv = getFloatTex(ctx, "vroughness", 0.001f);
        auto index = getFloatTex(ctx, "index", 1.5f);
        auto cauchyb = getFloatTex(ctx, "cauchyb", 0.f);
        const bool disp = ctx.Params().FindOneBool("dispersion", false);
        auto bumpMap = getBumpTex(ctx);
        // Biased per bounce throughput cap (0 = off). Optional firefly guard.
        const float energyCap = ctx.Params().FindOneFloat("energycap", 0.f);

        return std::make_shared<RoughGlassMaterial>(
            std::move(Kr), std::move(Kt), std::move(nu), std::move(nv),
            std::move(index), std::move(cauchyb), disp, std::move(bumpMap),
            energyCap);
    }

    LUX2_REGISTER_MATERIAL(RoughGlassMaterial, "roughglass");

} // namespace lux2
