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

#include "materials/glossytranslucent.h"

#include "core/bsdf_util.h"
#include "core/color/schlick_distribution.h"
#include "core/dynload.h"
#include "core/material_util.h"
#include "core/math/math.h"
#include "core/register.h"
#include "materials/schlick_brdf_util.h"

#include <enoki/array.h>

namespace lux2
{

    namespace
    {
        using schlickbrdf::Side;

        // Resolve the sided Schlick parameters (legacy GetBSDF clamps).
        struct Coeffs
        {
            SWCSpectrumP d, t; // clamped Kd, Kt
            Side front, back;
            FloatP roughness, anisotropy, broughness, banisotropy;
        };

        inline void foldSpec(const std::shared_ptr<ColorTexture> &Ks,
                             const std::shared_ptr<FloatTexture> &index,
                             const DifferentialGeometryP &dg,
                             const SpectrumWavelengthsP &sw, MaskP active,
                             SWCSpectrumP *out)
        {
            const FloatP i = index->Evaluate(dg, sw, active);
            const FloatP ti = (i - FloatP(1.f)) / (i + FloatP(1.f));
            SWCSpectrumP s = Ks->Evaluate(dg, sw, active);
            s = select(i > FloatP(0.f), s * (ti * ti), s);
            *out = min(max(s, FloatP(0.f)), FloatP(1.f));
        }

        inline void roughness(const std::shared_ptr<FloatTexture> &nu,
                              const std::shared_ptr<FloatTexture> &nv,
                              const DifferentialGeometryP &dg,
                              const SpectrumWavelengthsP &sw, MaskP active,
                              FloatP *r, FloatP *aniso)
        {
            // glossytranslucent clamps to [6e-3, 1] (legacy).
            const FloatP u =
                clamp(nu->Evaluate(dg, sw, active), FloatP(6e-3f), FloatP(1.f));
            const FloatP v =
                clamp(nv->Evaluate(dg, sw, active), FloatP(6e-3f), FloatP(1.f));
            const FloatP u2 = sqr(u), v2 = sqr(v);
            *r = u * v;
            *aniso = select(u2 < v2, FloatP(1.f) - u2 / max(v2, EPS_DENOM),
                            v2 / max(u2, EPS_DENOM) - FloatP(1.f));
        }

        inline Coeffs evaluateCoeffs(
            const DifferentialGeometryP &dg, const SpectrumWavelengthsP &sw,
            MaskP active, const std::shared_ptr<ColorTexture> &Kd,
            const std::shared_ptr<ColorTexture> &Kt,
            const std::shared_ptr<ColorTexture> &Ks,
            const std::shared_ptr<ColorTexture> &KsBf,
            const std::shared_ptr<ColorTexture> &Ka,
            const std::shared_ptr<ColorTexture> &KaBf,
            const std::shared_ptr<FloatTexture> &index,
            const std::shared_ptr<FloatTexture> &indexBf,
            const std::shared_ptr<FloatTexture> &depth,
            const std::shared_ptr<FloatTexture> &depthBf,
            const std::shared_ptr<FloatTexture> &nu,
            const std::shared_ptr<FloatTexture> &nuBf,
            const std::shared_ptr<FloatTexture> &nv,
            const std::shared_ptr<FloatTexture> &nvBf)
        {
            Coeffs c;
            c.d = min(max(Kd->Evaluate(dg, sw, active), FloatP(0.f)),
                      FloatP(1.f));
            c.t = min(max(Kt->Evaluate(dg, sw, active), FloatP(0.f)),
                      FloatP(1.f));
            foldSpec(Ks, index, dg, sw, active, &c.front.Rs);
            foldSpec(KsBf, indexBf, dg, sw, active, &c.back.Rs);
            c.front.Alpha = min(max(Ka->Evaluate(dg, sw, active), FloatP(0.f)),
                                FloatP(1.f));
            c.back.Alpha = min(max(KaBf->Evaluate(dg, sw, active), FloatP(0.f)),
                               FloatP(1.f));
            c.front.depth = depth->Evaluate(dg, sw, active);
            c.back.depth = depthBf->Evaluate(dg, sw, active);
            roughness(nu, nv, dg, sw, active, &c.roughness, &c.anisotropy);
            roughness(nuBf, nvBf, dg, sw, active, &c.broughness,
                      &c.banisotropy);
            return c;
        }
    } // namespace

    void GlossyTranslucentMaterial::SampleF(const SpectrumWavelengthsP &sw,
                                            const Vector3fP &wo,
                                            const DifferentialGeometryP &dg,
                                            const FloatP &u0, const FloatP &u1,
                                            const FloatP &u2,
                                            BSDFSampleP *sample,
                                            TransportMode mode,
                                            uint32_t typeMask,
                                            MaskP active) const
    {
        if (none(active))
            return;

        const Coeffs c = evaluateCoeffs(dg, sw, active, m_Kd, m_Kt, m_Ks,
                                        m_KsBf, m_Ka, m_KaBf, m_index,
                                        m_indexBf, m_depth, m_depthBf, m_nu,
                                        m_nuBf, m_nv, m_nvBf);
        const SchlickDistribution mdFront(c.roughness, c.anisotropy);
        const SchlickDistribution mdBack(c.broughness, c.banisotropy);
        const coating::Frame fr = coating::makeFrame(dg);
        const Vector3fP woL = fr.toLocal(wo);

        // Both lobes report Weight() == 1 and are always present; typeMask
        // drops an excluded lobe from the mixture.
        const bool reflIn =
            (typeMask & uint32_t(BSDFType::GlossyReflection)) != 0u;
        const bool tranIn =
            (typeMask & uint32_t(BSDFType::DiffuseTransmission)) != 0u;
        const FloatP wR = reflIn ? FloatP(1.f) : FloatP(0.f);
        const FloatP wT = tranIn ? FloatP(1.f) : FloatP(0.f);
        const FloatP total = wR + wT;
        const MaskP selOk = total > FloatP(0.f);

        // u2 *= totalWeight, scan in add order.
        const MaskP pickR =
            selOk && (((u2 * total) < wR) || !(wT > FloatP(0.f)));
        const FloatP w = select(pickR, wR, wT) / max(total, EPS_DENOM);

        // Sample the chosen lobe.
        Vector3fP wiReflL, wiTranL;
        FloatP pdfRefl, pdfTran;
        MaskP okRefl, okTran;
        schlickbrdf::sample(mdFront, mdBack, woL, u0, u1, &wiReflL, &pdfRefl,
                            &okRefl);
        schlickbrdf::btdfSample(woL, u0, u1, &wiTranL, &pdfTran, &okTran);

        const Vector3fP wiL = select(pickR, wiReflL, wiTranL);
        const FloatP pdfLobe = select(pickR, pdfRefl, pdfTran);
        const MaskP lobeSampleOk = select(pickR, okRefl, okTran);
        const Vector3fP wi = fr.toWorld(wiL);

        // f_local = F(eA, eB) / pdf_lobe where the cos slot follows
        // the mode (Radiance: sampled dir; Importance: wo).
        const bool rad = mode == TransportMode::Radiance;
        const Vector3fP eA = rad ? wiL : woL;
        const Vector3fP eB = rad ? woL : wiL;
        const SWCSpectrumP fRefl =
            schlickbrdf::fEvalDouble(c.front, mdFront, c.back, mdBack, c.d, eA,
                                     eB);
        const SWCSpectrumP fTran =
            schlickbrdf::btdfFEval(c.d, c.t, c.front, c.back, eA, eB);
        const SWCSpectrumP fLobe = select(pickR, fRefl, fTran);

        FloatP f = (fLobe / max(pdfLobe, EPS_DENOM)) / max(w, EPS_DENOM);
        FloatP pdf = pdfLobe * w;

        const FloatP st = sideTest(wo, wi, dg);
        const MaskP sameHemi = woL.z() * wiL.z() > FloatP(0.f);
        const MaskP lobeOk =
            select(pickR, sameHemi && (st > FloatP(0.f)),
                   (!sameHemi) && (st < FloatP(0.f)));
        const MaskP ok =
            active && selOk && lobeSampleOk && lobeOk && (w > FloatP(0.f));

        f = select(ok, f * modeJacobian(mode, st), SWCSpectrumP(0.f));
        // Relative mode applies to the reflection lane only; transmission can
        // legitimately exceed 1 by the eta^2 radiance Jacobian.
        f = applyEnergyCap(f, m_energyCap, st > FloatP(0.f));
        pdf = select(ok, pdf, FloatP(0.f));

        enoki::masked(sample->wi, active) = wi;
        enoki::masked(sample->f, active) = f;
        enoki::masked(sample->pdf, active) = pdf;
        enoki::masked(sample->eta, active) = FloatP(1.f);
        enoki::masked(sample->sampledType, active) =
            select(pickR, UInt32P(uint32_t(BSDFType::GlossyReflection)),
                   UInt32P(uint32_t(BSDFType::DiffuseTransmission)));
        enoki::masked(sample->specular, active) = MaskP(false);
    }

    FloatP GlossyTranslucentMaterial::Pdf(const SpectrumWavelengthsP &sw,
                                          const Vector3fP &wi,
                                          const Vector3fP &wo,
                                          const DifferentialGeometryP &dg,
                                          uint32_t typeMask, TransportMode,
                                          MaskP active) const
    {
        // Weight normalized mixture (legacy MultiBSDF::Pdf).
        const Coeffs c = evaluateCoeffs(dg, sw, active, m_Kd, m_Kt, m_Ks,
                                        m_KsBf, m_Ka, m_KaBf, m_index,
                                        m_indexBf, m_depth, m_depthBf, m_nu,
                                        m_nuBf, m_nv, m_nvBf);
        const SchlickDistribution mdFront(c.roughness, c.anisotropy);
        const SchlickDistribution mdBack(c.broughness, c.banisotropy);
        const coating::Frame fr = coating::makeFrame(dg);
        const Vector3fP woL = fr.toLocal(wo), wiL = fr.toLocal(wi);

        const bool reflIn =
            (typeMask & uint32_t(BSDFType::GlossyReflection)) != 0u;
        const bool tranIn =
            (typeMask & uint32_t(BSDFType::DiffuseTransmission)) != 0u;
        const FloatP wR = reflIn ? FloatP(1.f) : FloatP(0.f);
        const FloatP wT = tranIn ? FloatP(1.f) : FloatP(0.f);
        const FloatP total = max(wR + wT, EPS_DENOM);

        const MaskP sameHemi = woL.z() * wiL.z() > FloatP(0.f);
        const FloatP pdf =
            select(sameHemi,
                   schlickbrdf::pdfEval(mdFront, mdBack, woL, wiL) * wR,
                   schlickbrdf::btdfPdfEval(woL, wiL) * wT) /
            total;
        return select(active && ((wR + wT) > FloatP(0.f)), pdf, FloatP(0.f));
    }

    void GlossyTranslucentMaterial::Eval(const SpectrumWavelengthsP &sw,
                                         const Vector3fP &wi,
                                         const Vector3fP &wo,
                                         const DifferentialGeometryP &dg,
                                         TransportMode mode, BSDFEvalP *out,
                                         uint32_t typeMask, MaskP active) const
    {
        if (none(active))
            return;

        // Legacy NEE calls MultiBSDF::F(reverse=true), so st > 0 evaluates the
        // reflection BRDF F, st < 0 the translucent BTDF F.
        const Coeffs c = evaluateCoeffs(dg, sw, active, m_Kd, m_Kt, m_Ks,
                                        m_KsBf, m_Ka, m_KaBf, m_index,
                                        m_indexBf, m_depth, m_depthBf, m_nu,
                                        m_nuBf, m_nv, m_nvBf);
        const SchlickDistribution mdFront(c.roughness, c.anisotropy);
        const SchlickDistribution mdBack(c.broughness, c.banisotropy);
        const coating::Frame fr = coating::makeFrame(dg);
        const Vector3fP lightL = fr.toLocal(wi), eyeL = fr.toLocal(wo);

        const bool reflIn =
            (typeMask & uint32_t(BSDFType::GlossyReflection)) != 0u;
        const bool tranIn =
            (typeMask & uint32_t(BSDFType::DiffuseTransmission)) != 0u;
        SWCSpectrumP fRefl = reflIn
                                 ? schlickbrdf::fEvalDouble(c.front, mdFront,
                                                            c.back, mdBack, c.d,
                                                            lightL, eyeL)
                                 : SWCSpectrumP(0.f);
        SWCSpectrumP fTrans =
            tranIn ? schlickbrdf::btdfFEval(c.d, c.t, c.front, c.back, lightL,
                                            eyeL)
                   : SWCSpectrumP(0.f);

        const FloatP st = sideTest(wi, wo, dg);
        SWCSpectrumP f = select(st > FloatP(0.f), fRefl,
                                select(st < FloatP(0.f), fTrans,
                                       SWCSpectrumP(0.f)));
        f = f * modeJacobian(mode, st);
        // Relative mode is SampleF-only; Eval keeps absolute-only.
        f = applyEnergyCap(f, m_energyCap, MaskP(true), false);
        enoki::masked(out->f, active) = f;

        // Mixture solid angle densities for MIS (legacy MultiBSDF::Pdf both ways).
        const FloatP wR = reflIn ? FloatP(1.f) : FloatP(0.f);
        const FloatP wT = tranIn ? FloatP(1.f) : FloatP(0.f);
        const FloatP total = max(wR + wT, EPS_DENOM);
        const MaskP sameHemi = eyeL.z() * lightL.z() > FloatP(0.f);
        enoki::masked(out->pdf, active) =
            select(sameHemi,
                   schlickbrdf::pdfEval(mdFront, mdBack, eyeL, lightL) * wR,
                   schlickbrdf::btdfPdfEval(eyeL, lightL) * wT) /
            total;
        enoki::masked(out->pdfRev, active) =
            select(sameHemi,
                   schlickbrdf::pdfEval(mdFront, mdBack, lightL, eyeL) * wR,
                   schlickbrdf::btdfPdfEval(lightL, eyeL) * wT) /
            total;
    }

    std::shared_ptr<Material> GlossyTranslucentMaterial::CreateMaterial(
        const PluginContext &ctx)
    {
        auto Kd = getColorTex(ctx, "Kd", RGBColor(1.f));
        auto Kt = getColorTex(ctx, "Kt", RGBColor(1.f));
        auto Ks = getColorTex(ctx, "Ks", RGBColor(1.f));
        auto Ka = getColorTex(ctx, "Ka", RGBColor(0.f));
        auto index = getFloatTex(ctx, "index", 0.f);
        auto depth = getFloatTex(ctx, "d", 0.f);
        auto nu = getFloatTex(ctx, "uroughness", 0.1f);
        auto nv = getFloatTex(ctx, "vroughness", 0.1f);
        const bool mb = ctx.Params().FindOneBool("multibounce", false);
        auto bumpMap = getBumpTex(ctx);
        // Biased per bounce throughput cap (0 = off). Optional firefly guard.
        const float energyCap = ctx.Params().FindOneFloat("energycap", 0.f);

        // onesided (default true) copies the front parameters to the back.
        const bool ones = ctx.Params().FindOneBool("onesided", true);
        if (ones)
        {
            return std::make_shared<GlossyTranslucentMaterial>(
                Kd, Kt, Ks, Ks, Ka, Ka, index, index, depth, depth, nu, nu, nv,
                nv, mb, mb, bumpMap, energyCap);
        }

        auto Ks2 = getColorTex(ctx, "backface_Ks", RGBColor(0.f));
        auto Ka2 = getColorTex(ctx, "backface_Ka", RGBColor(0.f));
        auto index2 = getFloatTex(ctx, "backface_index", 0.f);
        auto depth2 = getFloatTex(ctx, "backface_d", 0.f);
        auto nu2 = getFloatTex(ctx, "backface_uroughness", 0.f);
        auto nv2 = getFloatTex(ctx, "backface_vroughness", 0.f);
        const bool mb2 =
            ctx.Params().FindOneBool("backface_multibounce", false);

        return std::make_shared<GlossyTranslucentMaterial>(
            Kd, Kt, Ks, Ks2, Ka, Ka2, index, index2, depth, depth2, nu, nu2, nv,
            nv2, mb, mb2, std::move(bumpMap), energyCap);
    }

    LUX2_REGISTER_MATERIAL(GlossyTranslucentMaterial, "glossytranslucent");

} // namespace lux2
