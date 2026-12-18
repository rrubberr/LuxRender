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

#include "materials/glossycoating.h"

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
        using coating::coatingFEval;
        using coating::coatingPdfEval;
        using coating::coatingWeight;
        using coating::Frame;
        using coating::makeFrame;
        using coating::slick;

        // Coefficient resolution (lordcrc clamps), coating only.
        struct Coeffs
        {
            SWCSpectrumP s, a; // index modulated spec, absorption
            FloatP roughness, anisotropy, depth;
        };

        inline Coeffs evaluateCoeffs(const DifferentialGeometryP &dg,
                                     const SpectrumWavelengthsP &sw, MaskP active,
                                     const std::shared_ptr<ColorTexture> &Ks,
                                     const std::shared_ptr<ColorTexture> &Ka,
                                     const std::shared_ptr<FloatTexture> &index,
                                     const std::shared_ptr<FloatTexture> &depth,
                                     const std::shared_ptr<FloatTexture> &nu,
                                     const std::shared_ptr<FloatTexture> &nv)
        {
            Coeffs c;
            // index > 0 folds the Schlick normal incidence term into Ks.
            const FloatP i = index->Evaluate(dg, sw, active);
            const FloatP ti = (i - FloatP(1.f)) / (i + FloatP(1.f));
            c.s = Ks->Evaluate(dg, sw, active);
            c.s = select(i > FloatP(0.f), c.s * (ti * ti), c.s);
            c.s = min(max(c.s, FloatP(0.f)), FloatP(1.f));

            c.a = min(max(Ka->Evaluate(dg, sw, active), FloatP(0.f)),
                      FloatP(1.f));

            const FloatP u =
                clamp(nu->Evaluate(dg, sw, active), FloatP(1e-6f), FloatP(1.f));
            const FloatP v =
                clamp(nv->Evaluate(dg, sw, active), FloatP(1e-6f), FloatP(1.f));
            const FloatP u2 = sqr(u), v2 = sqr(v);
            c.roughness = u * v;
            c.anisotropy = select(u2 < v2, FloatP(1.f) - u2 / max(v2, EPS_DENOM),
                                  v2 / max(u2, EPS_DENOM) - FloatP(1.f));
            c.depth = depth->Evaluate(dg, sw, active);
            return c;
        }

    } // namespace

    void GlossyCoatingMaterial::SampleF(const SpectrumWavelengthsP &sw,
                                        const Vector3fP &wo,
                                        const DifferentialGeometryP &dg,
                                        const FloatP &u0, const FloatP &u1,
                                        const FloatP &u3, BSDFSampleP *sample,
                                        TransportMode mode, uint32_t typeMask,
                                        MaskP active) const
    {
        if (none(active))
            return;

        const Coeffs c =
            evaluateCoeffs(dg, sw, active, m_Ks, m_Ka, m_index, m_depth, m_nu,
                           m_nv);
        const SchlickDistribution md(c.roughness, c.anisotropy);
        const Frame fr = makeFrame(dg);
        const Vector3fP woL = fr.toLocal(wo);
        const BSDF *base = m_base->GetBSDF(dg);

        // Component weights (SchlickBSDF). A lobe excluded by typeMask has
        // zero sampling weight and is dropped from the numerator too.
        const bool coatIn =
            (typeMask & uint32_t(BSDFType::GlossyReflection)) != 0u;
        const bool baseIn = (m_base->flags() & typeMask) != 0u;
        FloatP wCoating = coatingWeight(c.s, woL.z());
        FloatP wBase = FloatP(1.f) - wCoating;
        if (!coatIn)
            wCoating = FloatP(0.f);
        if (!baseIn)
            wBase = FloatP(0.f);
        const FloatP total = wCoating + wBase;
        const MaskP selOk = total > FloatP(0.f);

        const MaskP pickBase =
            selOk && (((u3 * total) < wBase) || !(wCoating > FloatP(0.f)));

        // Base layer sample (delegated BSDF, world space).
        BSDFSampleP bs;
        const FloatP u3b =
            select(wBase > FloatP(0.f), u3 * total / max(wBase, EPS_DENOM),
                   FloatP(0.f));
        base->SampleF(sw, wo, dg, u0, u1, u3b, &bs, mode, typeMask,
                      active && pickBase);
        // Undo the folded /pdf to recover raw f_bxdf (legacy baseF *= basePdf).
        const SWCSpectrumP rawBaseSampled = bs.f * bs.pdf;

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
        const bool rad = mode == TransportMode::Radiance;
        const FloatP denom = rad ? cosO : cosI;
        const FloatP other = rad ? cosI : cosO;
        const FloatP mb =
            m_multibounce
                ? other * clamp((FloatP(1.f) - Gc) /
                                    max(FloatP(4.f) * denom * other, EPS_DENOM),
                                FloatP(0.f), FloatP(1.f)) /
                      max(coatPdf, EPS_DENOM)
                : FloatP(0.f);
        const SWCSpectrumP coatSampled =
            slick(c.s, cosWH) *
            (dSpec / max(coatPdf, EPS_DENOM) * Gc /
                 max(FloatP(4.f) * denom, EPS_DENOM) +
             mb);
        // Raw coating f at the sampled direction (legacy coatingF *= coatingPdf).
        const SWCSpectrumP rawCoatSampled = coatSampled * coatPdf;

        const Vector3fP wiL = select(pickBase, fr.toLocal(bs.wi), wiCoatL);
        const Vector3fP wi = select(pickBase, bs.wi, fr.toWorld(wiCoatL));

        // ng side test (world). st > 0 reflection, st < 0 transmission.
        const FloatP st = sideTest(wo, wi, dg);
        const MaskP frontView = dot(wo, dg.ng) > FloatP(0.f);

        // The unpicked lobe is evaluated at the sampled direction
        const Vector3fP eA = rad ? wiL : woL;
        const Vector3fP eB = rad ? woL : wiL;

        // Coating term: sampled when picked, else evaluated raw.
        SWCSpectrumP coatingF =
            select(pickBase, coatingFEval(md, c.s, m_multibounce, eA, eB),
                   rawCoatSampled);
        FloatP coatingPdf =
            select(pickBase, coatingPdfEval(md, woL, wiL), coatPdf);

        // Base term is sampled when picked (raw), else delegated Eval/Pdf.
        const Vector3fP bA = rad ? wi : wo;
        const Vector3fP bB = rad ? wo : wi;
        BSDFEvalP bev;
        base->Eval(sw, bA, bB, dg, mode, &bev, typeMask, active && (!pickBase));
        const FloatP basePdfOther =
            base->Pdf(sw, wi, wo, dg, typeMask, mode, active && (!pickBase));
        SWCSpectrumP baseF =
            select(pickBase, rawBaseSampled, bev.f);
        FloatP basePdf = select(pickBase, bs.pdf, basePdfOther);

        // ng Jacobian applies to the coating term only (base carries its own).
        coatingF = coatingF * modeJacobian(mode, st);

        if (!coatIn)
            coatingF = SWCSpectrumP(0.f);
        if (!baseIn)
            baseF = SWCSpectrumP(0.f);

        // Absorption through the coating.
        const SWCSpectrumP aAbs =
            coatingAbsorption(c.a, c.depth, abs(wiL.z()), cosO);

        // Reflection blend coating + filtered base; back view:
        // base only. Transmission: filtered base only.
        Vector3fP hR = woL + wiL;
        hR = hR * rsqrt(max(dot(hR, hR), EPS_DENOM));
        const SWCSpectrumP Sr = slick(c.s, abs(dot(wiL, hR)));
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

        // Mixture density renormalised by the included lobe weight.
        const FloatP pdf =
            (coatingPdf * wCoating + basePdf * wBase) / max(total, EPS_DENOM);
        f = f / max(pdf, EPS_DENOM);

        // Chosen branch must succeed and st != 0.
        const MaskP coatOk = (woL.z() > FloatP(0.f)) &&
                             (wiCoatL.z() > FloatP(0.f)) && (coatPdf > FloatP(0.f));
        const MaskP branchOk = select(pickBase, bs.pdf > FloatP(0.f), coatOk);
        const MaskP ok = active && selOk && branchOk && neq(st, FloatP(0.f)) &&
                         (pdf > FloatP(0.f));
        f = select(ok, f, SWCSpectrumP(0.f));
        f = applyEnergyCap(f, m_energyCap);

        enoki::masked(sample->wi, active) = wi;
        enoki::masked(sample->f, active) = f;
        enoki::masked(sample->pdf, active) = select(ok, pdf, FloatP(0.f));
        enoki::masked(sample->eta, active) =
            select(pickBase, bs.eta, FloatP(1.f));
        enoki::masked(sample->sampledType, active) =
            select(pickBase, bs.sampledType,
                   UInt32P(uint32_t(BSDFType::GlossyReflection)));
        enoki::masked(sample->specular, active) =
            select(pickBase, bs.specular, MaskP(false));
    }

    FloatP GlossyCoatingMaterial::Pdf(const SpectrumWavelengthsP &sw,
                                      const Vector3fP &wi, const Vector3fP &wo,
                                      const DifferentialGeometryP &dg,
                                      uint32_t typeMask, TransportMode mode,
                                      MaskP active) const
    {
        if (none(active))
            return FloatP(0.f);

        const Coeffs c =
            evaluateCoeffs(dg, sw, active, m_Ks, m_Ka, m_index, m_depth, m_nu,
                           m_nv);
        const SchlickDistribution md(c.roughness, c.anisotropy);
        const Frame fr = makeFrame(dg);
        const Vector3fP woL = fr.toLocal(wo), wiL = fr.toLocal(wi);
        const BSDF *base = m_base->GetBSDF(dg);

        const FloatP wCoating = coatingWeight(c.s, woL.z());
        const FloatP wBase = FloatP(1.f) - wCoating;
        const FloatP basePdf =
            base->Pdf(sw, wi, wo, dg, typeMask, mode, active);
        return wBase * basePdf + wCoating * coatingPdfEval(md, woL, wiL);
    }

    void GlossyCoatingMaterial::Eval(const SpectrumWavelengthsP &sw,
                                     const Vector3fP &wi, const Vector3fP &wo,
                                     const DifferentialGeometryP &dg,
                                     TransportMode mode, BSDFEvalP *out,
                                     uint32_t typeMask, MaskP active) const
    {
        if (none(active))
            return;

        const bool coatIn =
            (typeMask & uint32_t(BSDFType::GlossyReflection)) != 0u;
        const bool baseIn = (m_base->flags() & typeMask) != 0u;

        // Legacy NEE calls SchlickBSDF::F(sw, woW=light, wiW=eye, reverse=true).
        // Mapping: legacy wo <-> lux2 wi (light), legacy wi <-> lux2 wo (eye).
        const Coeffs c =
            evaluateCoeffs(dg, sw, active, m_Ks, m_Ka, m_index, m_depth, m_nu,
                           m_nv);
        const SchlickDistribution md(c.roughness, c.anisotropy);
        const Frame fr = makeFrame(dg);
        const Vector3fP lightL = fr.toLocal(wi), eyeL = fr.toLocal(wo);
        const BSDF *base = m_base->GetBSDF(dg);

        const SWCSpectrumP aAbs =
            coatingAbsorption(c.a, c.depth, abs(eyeL.z()), abs(lightL.z()));

        const FloatP st = sideTest(wi, wo, dg); // dot(eye,ng)/dot(light,ng)
        const MaskP frontLight = dot(wi, dg.ng) > FloatP(0.f);

        // Coating + filtered base (front-lit), base only otherwise.
        SWCSpectrumP coatingF = coatingFEval(md, c.s, m_multibounce, lightL, eyeL);
        if (mode == TransportMode::Importance)
            coatingF = coatingF * abs(st);
        if (!coatIn)
            coatingF = SWCSpectrumP(0.f);

        BSDFEvalP bev;
        base->Eval(sw, wi, wo, dg, mode, &bev, typeMask, active);
        SWCSpectrumP baseF = bev.f;
        if (!baseIn)
            baseF = SWCSpectrumP(0.f);

        Vector3fP hR = lightL + eyeL;
        hR = hR * rsqrt(max(dot(hR, hR), EPS_DENOM));
        const SWCSpectrumP Sr = slick(c.s, abs(dot(eyeL, hR)));
        const SWCSpectrumP fRefl =
            select(frontLight, coatingF + aAbs * (FloatP(1.f) - Sr) * baseF,
                   baseF);

        Vector3fP hT(lightL.x() + eyeL.x(), lightL.y() + eyeL.y(),
                     lightL.z() - eyeL.z());
        hT = hT * rsqrt(max(dot(hT, hT), EPS_DENOM));
        const SWCSpectrumP St = slick(c.s, abs(dot(lightL, hT)));
        const SWCSpectrumP fTrans =
            aAbs * sqrt(max(FloatP(1.f) - St, FloatP(0.f))) * baseF;

        SWCSpectrumP f = select(st > FloatP(0.f), fRefl,
                                select(st < FloatP(0.f), fTrans,
                                       SWCSpectrumP(0.f)));
        // Relative mode is SampleF-only; Eval keeps absolute-only.
        f = applyEnergyCap(f, m_energyCap, MaskP(true), false);
        enoki::masked(out->f, active) = f;

        // Mixture solid angle densities for MIS.
        const FloatP wCoatEye = coatingWeight(c.s, eyeL.z());
        const FloatP wCoatLight = coatingWeight(c.s, lightL.z());
        const FloatP baseFwd =
            base->Pdf(sw, wi, wo, dg, typeMask, mode, active); // pdf(light|eye)
        const FloatP baseRev =
            base->Pdf(sw, wo, wi, dg, typeMask, mode, active); // pdf(eye|light)
        const FloatP fwd = (FloatP(1.f) - wCoatEye) * baseFwd +
                           wCoatEye * coatingPdfEval(md, eyeL, lightL);
        const FloatP rev = (FloatP(1.f) - wCoatLight) * baseRev +
                           wCoatLight * coatingPdfEval(md, lightL, eyeL);
        enoki::masked(out->pdf, active) = fwd;
        enoki::masked(out->pdfRev, active) = rev;
    }

    void GlossyCoatingMaterial::ApplyBump(DifferentialGeometryP *dg,
                                          MaskP active) const
    {
        if (none(active))
            return;
        // The coating has no bump texture; defer to the base.
        const BSDF *base = m_base->GetBSDF(*dg);
        base->ApplyBump(dg, active);
    }

    std::shared_ptr<Material> GlossyCoatingMaterial::CreateMaterial(
        const PluginContext &ctx)
    {
        auto base = getNamedMaterial(ctx, "basematerial");
        if (!base)
        {
            LOG(LUX_ERROR, LUX_BADTOKEN)
                << "Base material for glossycoating is incorrect";
            return nullptr;
        }
        auto Ks = getColorTex(ctx, "Ks", RGBColor(1.f));
        auto Ka = getColorTex(ctx, "Ka", RGBColor(0.f));
        auto index = getFloatTex(ctx, "index", 0.f);
        auto depth = getFloatTex(ctx, "d", 0.f);
        auto nu = getFloatTex(ctx, "uroughness", 0.1f);
        auto nv = getFloatTex(ctx, "vroughness", 0.1f);
        const bool mb = ctx.Params().FindOneBool("multibounce", false);
        const float energyCap =
            ctx.Params().FindOneFloat("energycap", 0.f);

        return std::make_shared<GlossyCoatingMaterial>(
            std::move(base), std::move(Ks), std::move(Ka), std::move(index),
            std::move(depth), std::move(nu), std::move(nv), mb, energyCap);
    }

    LUX2_REGISTER_MATERIAL(GlossyCoatingMaterial, "glossycoating");

} // namespace lux2
