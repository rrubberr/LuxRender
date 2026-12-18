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

#include "materials/mix.h"

#include "core/dynload.h"
#include "core/material_util.h"
#include "core/math/math.h"
#include "core/register.h"

#include <enoki/array.h>

namespace lux2
{

    namespace
    {
        // Resolve the per-lane blend weights. amt -> mat2, 1-amt -> mat1;
        // a component with no lobe matching typeMask is dropped.
        struct Weights
        {
            FloatP w1, w2, total;
        };

        inline Weights evalWeights(const DifferentialGeometryP &dg,
                                   const SpectrumWavelengthsP &sw, MaskP active,
                                   const std::shared_ptr<FloatTexture> &amount,
                                   uint32_t typeMask,
                                   const std::shared_ptr<Material> &mat1,
                                   const std::shared_ptr<Material> &mat2)
        {
            const FloatP amt =
                clamp(amount->Evaluate(dg, sw, active), FloatP(0.f), FloatP(1.f));
            const bool has1 = (mat1->flags() & typeMask) != 0u;
            const bool has2 = (mat2->flags() & typeMask) != 0u;
            Weights w;
            w.w1 = has1 ? (FloatP(1.f) - amt) : FloatP(0.f);
            w.w2 = has2 ? amt : FloatP(0.f);
            w.total = w.w1 + w.w2;
            return w;
        }

        // Eval only writes its active lanes (and returns early if there are
        // none), so every output must start at zero.
        inline void clearEval(BSDFEvalP &e)
        {
            e.f = SWCSpectrumP(0.f);
            e.pdf = FloatP(0.f);
            e.pdfRev = FloatP(0.f);
        }
    } // namespace

    void MixMaterial::SampleF(const SpectrumWavelengthsP &sw,
                              const Vector3fP &wo,
                              const DifferentialGeometryP &dg,
                              const FloatP &u0, const FloatP &u1,
                              const FloatP &u3, BSDFSampleP *sample,
                              TransportMode mode, uint32_t typeMask,
                              MaskP active) const
    {
        if (none(active))
            return;

        const Weights w =
            evalWeights(dg, sw, active, m_amount, typeMask, m_mat1, m_mat2);
        const BSDF *b1 = m_mat1->GetBSDF(dg);
        const BSDF *b2 = m_mat2->GetBSDF(dg);

        // totalWeight == 1 (weights are amt / 1-amt), so u3 selects directly by
        // mat1 first (add order), then mat2.
        const MaskP selOk = w.total > FloatP(0.f);
        const MaskP pick1 = selOk && (u3 * w.total < w.w1);

        // Sample the chosen component with u3 renormalised into its own range.
        BSDFSampleP s1, s2;
        const FloatP u3_1 = select(w.w1 > FloatP(0.f), u3 / max(w.w1, EPS_DENOM),
                                   FloatP(0.f));
        const FloatP u3_2 = select(w.w2 > FloatP(0.f),
                                   (u3 * w.total - w.w1) / max(w.w2, EPS_DENOM),
                                   FloatP(0.f));
        b1->SampleF(sw, wo, dg, u0, u1, u3_1, &s1, mode, typeMask,
                    active && pick1);
        b2->SampleF(sw, wo, dg, u0, u1, u3_2, &s2, mode, typeMask,
                    active && (!pick1));

        const Vector3fP wi = select(pick1, s1.wi, s2.wi);
        // Selection density of the picked component (legacy *pdf *= w).
        const FloatP selPdf = select(pick1, s1.pdf * w.w1, s2.pdf * w.w2);
        const MaskP specular = select(pick1, s1.specular, s2.specular);

        // Legacy mixture correction branch.
        BSDFEvalP o1, o2;
        clearEval(o1);
        clearEval(o2);
        const MaskP corr = active && !specular;
        // Evaluate the component that was NOT picked in each lane.
        b1->Eval(sw, wi, wo, dg, mode, &o1, typeMask,
                 corr && (!pick1) && (w.w1 > FloatP(0.f)));
        b2->Eval(sw, wi, wo, dg, mode, &o2, typeMask,
                 corr && pick1 && (w.w2 > FloatP(0.f)));

        // pick1 -> other is mat2 (weight w2, Eval o2); pick2 -> mat1 (w1, o1).
        const SWCSpectrumP f =
            select(pick1, s1.f * selPdf + w.w2 * o2.f,
                   s2.f * selPdf + w.w1 * o1.f);
        const FloatP pdf =
            select(pick1, selPdf + w.w2 * o2.pdf, selPdf + w.w1 * o1.pdf);

        // Legacy divides by the mixture pdf.
        const MaskP ok = active && selOk && (pdf > FloatP(0.f));
        // Relative mode applies only where the picked component is a
        // reflection lobe; a transmission component can legitimately exceed 1.
        const UInt32P selType = select(pick1, s1.sampledType, s2.sampledType);
        const MaskP reflLane = has_flag(selType, BSDFType::Reflection);
        const SWCSpectrumP fOut = applyEnergyCap(
            select(ok, f / max(pdf, EPS_DENOM), SWCSpectrumP(0.f)), m_energyCap,
            reflLane);

        enoki::masked(sample->wi, active) = wi;
        enoki::masked(sample->f, active) = fOut;
        enoki::masked(sample->pdf, active) = select(ok, pdf / max(w.total, EPS_DENOM),
                                                    FloatP(0.f));
        enoki::masked(sample->eta, active) =
            select(pick1, s1.eta, s2.eta);
        enoki::masked(sample->sampledType, active) =
            select(pick1, s1.sampledType, s2.sampledType);
        enoki::masked(sample->specular, active) =
            select(pick1, s1.specular, s2.specular);
    }

    FloatP MixMaterial::Pdf(const SpectrumWavelengthsP &sw, const Vector3fP &wi,
                            const Vector3fP &wo, const DifferentialGeometryP &dg,
                            uint32_t typeMask, TransportMode mode,
                            MaskP active) const
    {
        if (none(active))
            return FloatP(0.f);

        const Weights w =
            evalWeights(dg, sw, active, m_amount, typeMask, m_mat1, m_mat2);
        const BSDF *b1 = m_mat1->GetBSDF(dg);
        const BSDF *b2 = m_mat2->GetBSDF(dg);

        const FloatP p1 =
            b1->Pdf(sw, wi, wo, dg, typeMask, mode, active && (w.w1 > FloatP(0.f)));
        const FloatP p2 =
            b2->Pdf(sw, wi, wo, dg, typeMask, mode, active && (w.w2 > FloatP(0.f)));

        return select(active, (w.w1 * p1 + w.w2 * p2) / max(w.total, EPS_DENOM),
                      FloatP(0.f));
    }

    void MixMaterial::Eval(const SpectrumWavelengthsP &sw, const Vector3fP &wi,
                           const Vector3fP &wo, const DifferentialGeometryP &dg,
                           TransportMode mode, BSDFEvalP *out,
                           uint32_t typeMask, MaskP active) const
    {
        if (none(active))
            return;

        const Weights w =
            evalWeights(dg, sw, active, m_amount, typeMask, m_mat1, m_mat2);
        const BSDF *b1 = m_mat1->GetBSDF(dg);
        const BSDF *b2 = m_mat2->GetBSDF(dg);

        // Legacy MixBSDF::F = (w1*F1 + w2*F2) / totalWeight.
        BSDFEvalP e1, e2;
        clearEval(e1);
        clearEval(e2);
        b1->Eval(sw, wi, wo, dg, mode, &e1, typeMask,
                 active && (w.w1 > FloatP(0.f)));
        b2->Eval(sw, wi, wo, dg, mode, &e2, typeMask,
                 active && (w.w2 > FloatP(0.f)));

        const FloatP invTotal = FloatP(1.f) / max(w.total, EPS_DENOM);
        // Relative mode is SampleF-only; Eval keeps absolute-only.
        enoki::masked(out->f, active) =
            applyEnergyCap(select(active, (w.w1 * e1.f + w.w2 * e2.f) * invTotal,
                                   SWCSpectrumP(0.f)),
                           m_energyCap, MaskP(true), false);
        enoki::masked(out->pdf, active) =
            select(active, (w.w1 * e1.pdf + w.w2 * e2.pdf) * invTotal,
                   FloatP(0.f));
        enoki::masked(out->pdfRev, active) =
            select(active, (w.w1 * e1.pdfRev + w.w2 * e2.pdfRev) * invTotal,
                   FloatP(0.f));
    }

    void MixMaterial::ApplyBump(DifferentialGeometryP *dg, MaskP active) const
    {
        if (none(active))
            return;

        // Bump/alpha are not lobe filtered so weights come straight from the
        // amount texture.
        const SpectrumWavelengthsP sw0{};
        const FloatP amt =
            clamp(m_amount->Evaluate(*dg, sw0, active), FloatP(0.f), FloatP(1.f));
        const MaskP pick1 = amt <= FloatP(0.5f);

        const BSDF *b1 = m_mat1->GetBSDF(*dg);
        const BSDF *b2 = m_mat2->GetBSDF(*dg);
        // Each lane bumped by its dominant component only.
        b1->ApplyBump(dg, active && pick1);
        b2->ApplyBump(dg, active && (!pick1));
    }

    UInt32P MixMaterial::PickChildID(const DifferentialGeometryP &dg,
                                     const SpectrumWavelengthsP &sw,
                                     const FloatP &u, MaskP active) const
    {
        const FloatP amt =
            clamp(m_amount->Evaluate(dg, sw, active), FloatP(0.f), FloatP(1.f));
        // mat1 weight = 1 - amt (same convention as SampleF): picked while
        // u < w1. amt=1 -> always mat2; amt=0 -> always mat1.
        const MaskP pick1 = u < (FloatP(1.f) - amt);
        return select(pick1, UInt32P(m_id1), UInt32P(m_id2));
    }

    std::shared_ptr<Material> MixMaterial::CreateMaterial(const PluginContext &ctx)
    {
        auto amount = getFloatTex(ctx, "amount", 0.5f);
        auto mat1 = getNamedMaterial(ctx, "namedmaterial1");
        if (!mat1)
        {
            LOG(LUX_ERROR, LUX_BADTOKEN)
                << "First material of the mix is incorrect";
            return nullptr;
        }
        auto mat2 = getNamedMaterial(ctx, "namedmaterial2");
        if (!mat2)
        {
            LOG(LUX_ERROR, LUX_BADTOKEN)
                << "Second material of the mix is incorrect";
            return nullptr;
        }
        // Biased per bounce throughput cap (0 = off). Optional firefly guard.
        const float energyCap = ctx.Params().FindOneFloat("energycap", 0.f);
        return std::make_shared<MixMaterial>(std::move(amount), std::move(mat1),
                                             std::move(mat2), energyCap);
    }

    LUX2_REGISTER_MATERIAL(MixMaterial, "mix");

} // namespace lux2
