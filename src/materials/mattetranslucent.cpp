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

#include "materials/mattetranslucent.h"

#include "core/bsdf_util.h"
#include "core/dynload.h"
#include "core/material_util.h"
#include "core/math/math.h"
#include "core/orennayar_util.h"
#include "core/register.h"
#include "core/sampling.h"

#include <enoki/array.h>

namespace lux2
{

    void MatteTranslucentMaterial::coefficients(
        const DifferentialGeometryP &dg, const SpectrumWavelengthsP &sw,
        MaskP active, SWCSpectrumP *R, SWCSpectrumP *T, FloatP *A,
        FloatP *B) const
    {
        // lordcrc clamp where Kr/Kt are [0,1] to avoid >1 reflection.
        *R = min(max(m_Kr->Evaluate(dg, sw, active), FloatP(0.f)),
                 FloatP(1.f));
        *T = min(max(m_Kt->Evaluate(dg, sw, active), FloatP(0.f)),
                 FloatP(1.f));
        if (m_energyConserving)
            *T = (*T) * (FloatP(1.f) - *R);

        const OrenNayarCoeffs c =
            orenNayarCoeffs(m_sigma->Evaluate(dg, sw, active));
        *A = c.A;
        *B = c.B;
    }

    void MatteTranslucentMaterial::SampleF(const SpectrumWavelengthsP &sw,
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

        SWCSpectrumP R, T;
        FloatP A, B;
        coefficients(dg, sw, active, &R, &T, &A, &B);

        // Legacy MultiBSDF<2> reflection lobe present when !R.Black(),
        // transmission lobe present when !T.Black(); both Weight() == 1.
        const bool reflIn =
            (typeMask & uint32_t(BSDFType::DiffuseReflection)) != 0u;
        const bool tranIn =
            (typeMask & uint32_t(BSDFType::DiffuseTransmission)) != 0u;
        FloatP wR = reflIn ? select(abs(R) > FloatP(0.f), FloatP(1.f),
                                    FloatP(0.f))
                           : FloatP(0.f);
        FloatP wT = tranIn ? select(abs(T) > FloatP(0.f), FloatP(1.f),
                                    FloatP(0.f))
                           : FloatP(0.f);
        const FloatP total = wR + wT;
        const MaskP selOk = total > FloatP(0.f);

        // u2 *= totalWeight, in add order (reflection first).
        const MaskP pickR =
            selOk && (((u2 * total) < wR) || !(wT > FloatP(0.f)));
        const FloatP w = select(pickR, wR, wT) / max(total, EPS_DENOM);

        // Both lobes cosine sample the hemisphere about the unflipped shading
        // normal (legacy Lambertian/OrenNayar SampleF), then BRDFToBTDF mirrors
        // the transmission sample into the opposite hemisphere.
        const Vector3fP wiBase = cosineSampleHemisphere(dg.n, wo, u0, u1);
        const FloatP cosN = dot(wiBase, dg.n);
        const Vector3fP nvec(dg.n.x(), dg.n.y(), dg.n.z());
        const Vector3fP wiTrans = wiBase - nvec * (FloatP(2.f) * cosN);
        const Vector3fP wi = select(pickR, wiBase, wiTrans);

        const FloatP cosO = dot(wo, dg.n);
        const FloatP cosI = dot(wi, dg.n);
        const FloatP on = orenNayarTerm({A, B}, wo, wi, dg.n);
        const SWCSpectrumP K = select(pickR, R, T);

        // Eye path (Radiance == reverse=true) f = ON * K. Importance folds
        // |cos_o / cos_i| (lobe SampleF) then the ng Jacobian (MultiBSDF).
        FloatP fLocal = on * K;
        if (mode == TransportMode::Importance)
            fLocal = fLocal * abs(cosO / max(abs(cosI), EPS_DENOM));

        // Mixture gain f = f_local / w, pdf = pdf_lobe * w.
        const FloatP pdfLobe = abs(cosI) * INVPI;
        FloatP f = fLocal / max(w, EPS_DENOM);
        FloatP pdf = pdfLobe * w;

        const FloatP st = sideTest(wo, wi, dg);
        const MaskP sameHemi = dot(wo, dg.n) * cosI > FloatP(0.f);
        // Reflection needs the same side and st > 0; transmission the opposite
        // side and st < 0.
        const MaskP lobeOk =
            select(pickR, sameHemi && (st > FloatP(0.f)),
                   (!sameHemi) && (st < FloatP(0.f)));
        const MaskP ok = active && selOk && lobeOk && (w > FloatP(0.f));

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
            select(pickR, UInt32P(uint32_t(BSDFType::DiffuseReflection)),
                   UInt32P(uint32_t(BSDFType::DiffuseTransmission)));
        enoki::masked(sample->specular, active) = MaskP(false);
    }

    FloatP MatteTranslucentMaterial::Pdf(const SpectrumWavelengthsP &sw,
                                         const Vector3fP &wi,
                                         const Vector3fP &wo,
                                         const DifferentialGeometryP &dg,
                                         uint32_t typeMask, TransportMode,
                                         MaskP active) const
    {
        // Weight normalized mixture (legacy MultiBSDF::Pdf).
        SWCSpectrumP R, T;
        FloatP A, B;
        coefficients(dg, sw, active, &R, &T, &A, &B);

        const bool reflIn =
            (typeMask & uint32_t(BSDFType::DiffuseReflection)) != 0u;
        const bool tranIn =
            (typeMask & uint32_t(BSDFType::DiffuseTransmission)) != 0u;
        FloatP wR = reflIn ? select(abs(R) > FloatP(0.f), FloatP(1.f),
                                    FloatP(0.f))
                           : FloatP(0.f);
        FloatP wT = tranIn ? select(abs(T) > FloatP(0.f), FloatP(1.f),
                                    FloatP(0.f))
                           : FloatP(0.f);
        const FloatP total = wR + wT;

        const MaskP sameHemi = dot(wo, dg.n) * dot(wi, dg.n) > FloatP(0.f);
        const FloatP cosI = abs(dot(wi, dg.n)) * INVPI;
        const FloatP pdf =
            select(sameHemi, cosI * wR, cosI * wT) / max(total, EPS_DENOM);
        return select(active && (total > FloatP(0.f)), pdf, FloatP(0.f));
    }

    void MatteTranslucentMaterial::Eval(const SpectrumWavelengthsP &sw,
                                        const Vector3fP &wi,
                                        const Vector3fP &wo,
                                        const DifferentialGeometryP &dg,
                                        TransportMode mode, BSDFEvalP *out,
                                        uint32_t typeMask, MaskP active) const
    {
        if (none(active))
            return;

        // Legacy NEE calls MultiBSDF::F(reverse=true); st > 0 evaluates the
        // reflection lobe F, st < 0 the BRDFToBTDF F.
        SWCSpectrumP R, T;
        FloatP A, B;
        coefficients(dg, sw, active, &R, &T, &A, &B);

        const FloatP cosL = abs(dot(wi, dg.n));
        const FloatP on = orenNayarTerm({A, B}, wi, wo, dg.n);
        const SWCSpectrumP fBase = INVPI * cosL * on;

        const bool reflIn =
            (typeMask & uint32_t(BSDFType::DiffuseReflection)) != 0u;
        const bool tranIn =
            (typeMask & uint32_t(BSDFType::DiffuseTransmission)) != 0u;
        SWCSpectrumP fRefl = reflIn ? fBase * R : SWCSpectrumP(0.f);
        SWCSpectrumP fTrans = tranIn ? fBase * T : SWCSpectrumP(0.f);

        const FloatP st = sideTest(wi, wo, dg);
        SWCSpectrumP f = select(st > FloatP(0.f), fRefl,
                                select(st < FloatP(0.f), fTrans,
                                       SWCSpectrumP(0.f)));
        f = f * modeJacobian(mode, st);
        // Relative mode is SampleF-only; Eval keeps absolute-only.
        f = applyEnergyCap(f, m_energyCap, MaskP(true), false);

        enoki::masked(out->f, active) = f;

        // Mixture solid angle densities for MIS (legacy MultiBSDF::Pdf both ways).
        FloatP wR = reflIn ? select(abs(R) > FloatP(0.f), FloatP(1.f),
                                    FloatP(0.f))
                           : FloatP(0.f);
        FloatP wT = tranIn ? select(abs(T) > FloatP(0.f), FloatP(1.f),
                                    FloatP(0.f))
                           : FloatP(0.f);
        const FloatP total = max(wR + wT, EPS_DENOM);
        const MaskP sameHemi = dot(wo, dg.n) * dot(wi, dg.n) > FloatP(0.f);
        enoki::masked(out->pdf, active) =
            select(sameHemi, abs(dot(wi, dg.n)) * INVPI * wR,
                   abs(dot(wi, dg.n)) * INVPI * wT) /
            total;
        enoki::masked(out->pdfRev, active) =
            select(sameHemi, abs(dot(wo, dg.n)) * INVPI * wR,
                   abs(dot(wo, dg.n)) * INVPI * wT) /
            total;
    }

    std::shared_ptr<Material> MatteTranslucentMaterial::CreateMaterial(
        const PluginContext &ctx)
    {
        auto Kr = getColorTex(ctx, "Kr", RGBColor(1.f));
        auto Kt = getColorTex(ctx, "Kt", RGBColor(1.f));
        auto sigma = getFloatTex(ctx, "sigma", 0.f);
        const bool conserving =
            ctx.Params().FindOneBool("energyconserving", false);
        auto bumpMap = getBumpTex(ctx);
        // Biased per bounce throughput cap (0 = off). Optional firefly guard.
        const float energyCap = ctx.Params().FindOneFloat("energycap", 0.f);
        return std::make_shared<MatteTranslucentMaterial>(
            std::move(Kr), std::move(Kt), std::move(sigma), conserving,
            std::move(bumpMap), energyCap);
    }

    LUX2_REGISTER_MATERIAL(MatteTranslucentMaterial, "mattetranslucent");

} // namespace lux2
