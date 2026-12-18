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

#include "materials/velvet.h"

#include "core/bsdf_util.h"
#include "core/dynload.h"
#include "core/material_util.h"
#include "core/math/math.h"
#include "core/register.h"
#include "core/sampling.h"

#include <enoki/array.h>

namespace lux2
{

    namespace
    {
        // Koenig & Pont phase function; is a Legendre expansion truncated to the
        // first three coefficients (the leading term is assumed 1.0).

        // Legacy computes B = 3*ct and
        //   p = 1 + A1*ct + A2*0.5*(B*ct - 1) + A3*0.5*(5*ct^3 - B),
        // i.e. P1, P2 and P3 weighted by A1..A3.
        inline FloatP velvetPhase(const FloatP &ct, const FloatP &A1,
                                  const FloatP &A2, const FloatP &A3)
        {
            const FloatP B = FloatP(3.f) * ct;
            return FloatP(1.f) + A1 * ct +
                   A2 * FloatP(0.5) * (B * ct - FloatP(1.f)) +
                   A3 * FloatP(0.5) *
                       (FloatP(5.f) * ct * ct * ct - B);
        }
    } // namespace

    void VelvetMaterial::coefficients(const DifferentialGeometryP &dg,
                                      const SpectrumWavelengthsP &sw,
                                      MaskP active, SWCSpectrumP *R,
                                      FloatP *A1, FloatP *A2, FloatP *A3,
                                      FloatP *delta) const
    {
        // Legacy GetBSDF clamps: Kd to [0,1], p1/p2/p3 to [-100,100] and
        // thickness (delta) to [0,1].
        *R = min(max(m_Kd->Evaluate(dg, sw, active), FloatP(0.f)),
                 FloatP(1.f));
        *A1 = min(max(m_P1->Evaluate(dg, sw, active), FloatP(-100.f)),
                  FloatP(100.f));
        *A2 = min(max(m_P2->Evaluate(dg, sw, active), FloatP(-100.f)),
                  FloatP(100.f));
        *A3 = min(max(m_P3->Evaluate(dg, sw, active), FloatP(-100.f)),
                  FloatP(100.f));
        *delta = min(max(m_thickness->Evaluate(dg, sw, active), FloatP(0.f)),
                     FloatP(1.f));
    }

    void VelvetMaterial::SampleF(const SpectrumWavelengthsP &sw,
                                 const Vector3fP &wo,
                                 const DifferentialGeometryP &dg,
                                 const FloatP &u0, const FloatP &u1,
                                 const FloatP &, BSDFSampleP *sample,
                                 TransportMode mode, uint32_t typeMask,
                                 MaskP active) const
    {
        if (none(active))
            return;

        SWCSpectrumP R;
        FloatP A1, A2, A3, delta;
        coefficients(dg, sw, active, &R, &A1, &A2, &A3, &delta);

        // Legacy Asperity has no SampleF, so base BxDF::SampleF cosine-samples
        // the hemisphere about the unflipped shading normal and flips on wo's
        // side.
        const Vector3fP wi = cosineSampleHemisphere(dg.n, wo, u0, u1);
        const MaskP sameHemi = sameHemisphere(wo, wi, dg.n);

        const FloatP cosO = dot(wo, dg.n);
        const FloatP cosI = dot(wi, dg.n);

        // costheta = Dot(-wo, wi) is symmetric in the two directions, so it is
        // the same whether legacy evaluates F(wi, wo) (Radiance) or F(wo, wi)
        // (Importance).
        const FloatP ct = -dot(wo, wi);

        // BRDF value before the sampling division: phase/(4*pi) * delta /
        // |CosTheta(wi)|, clamped to [0,1].
        const bool rad = mode == TransportMode::Radiance;
        const FloatP den = rad ? abs(cosO) : abs(cosI);
        FloatP p = velvetPhase(ct, A1, A2, A3) / (FloatP(4.f) * PI);
        p = min(max(p * delta / max(den, EPS_DENOM), FloatP(0.f)), FloatP(1.f));
        SWCSpectrumP f = p * R;

        // Base BxDF::SampleF divides the folded value by the cosine pdf.
        const FloatP pdf = abs(cosI) * INVPI;
        f = f / max(pdf, EPS_DENOM);

        // SingleBSDF ng side test.
        const FloatP st = sideTest(wo, wi, dg);
        const MaskP ok = active && sameHemi && (st > FloatP(0.f)) &&
                         ((typeMask & uint32_t(BSDFType::DiffuseReflection)) !=
                          0u);

        f = select(ok, f * modeJacobian(mode, st), SWCSpectrumP(0.f));
        f = applyEnergyCap(f, m_energyCap);

        enoki::masked(sample->wi, active) = wi;
        enoki::masked(sample->f, active) = f;
        enoki::masked(sample->pdf, active) = select(ok, pdf, FloatP(0.f));
        enoki::masked(sample->eta, active) = FloatP(1.f);
        enoki::masked(sample->sampledType, active) =
            UInt32P(uint32_t(BSDFType::DiffuseReflection));
        enoki::masked(sample->specular, active) = MaskP(false);
    }

    void VelvetMaterial::Eval(const SpectrumWavelengthsP &sw,
                              const Vector3fP &wi, const Vector3fP &wo,
                              const DifferentialGeometryP &dg,
                              TransportMode mode, BSDFEvalP *out,
                              uint32_t typeMask, MaskP active) const
    {
        if (none(active))
            return;
        // Velvet is a single diffuse reflection lobe; nothing to restrict.
        (void)typeMask;

        // Legacy NEE calls SingleBSDF::F(sw, wlW=light, weW=eye, reverse=true)
        // where Asperity F() is non-empty, so velvet contributes to NEE.
        SWCSpectrumP R;
        FloatP A1, A2, A3, delta;
        coefficients(dg, sw, active, &R, &A1, &A2, &A3, &delta);

        // Legacy F(wo=light, wi=eye): costheta = Dot(-light, eye) and the BRDF
        // divides by CosTheta(wi) = CosTheta(eye).
        const FloatP ct = -dot(wi, wo);
        const FloatP den = abs(dot(wo, dg.n));
        FloatP p = velvetPhase(ct, A1, A2, A3) / (FloatP(4.f) * PI);
        p = min(max(p * delta / max(den, EPS_DENOM), FloatP(0.f)), FloatP(1.f));
        SWCSpectrumP f = p * R;

        // Legacy side test in F of Dot(wo_eye, ng) / Dot(wi_light, ng); st < 0
        // rejects the BRDF, st == 0 rejects everything.
        const FloatP st = sideTest(wi, wo, dg);
        const MaskP ok = active && (st > FloatP(0.f));
        f = select(ok, f * modeJacobian(mode, st), SWCSpectrumP(0.f));
        // Relative mode is SampleF-only; Eval keeps absolute-only.
        f = applyEnergyCap(f, m_energyCap, MaskP(true), false);

        enoki::masked(out->f, active) = f;
        // Solid angle densities for MIS (legacy BxDF::Pdf both ways).
        const MaskP sameHemi = sameHemisphere(wo, wi, dg.n);
        enoki::masked(out->pdf, active) =
            select(sameHemi, abs(dot(wi, dg.n)) * INVPI, FloatP(0.f));
        enoki::masked(out->pdfRev, active) =
            select(sameHemi, abs(dot(wo, dg.n)) * INVPI, FloatP(0.f));
    }

    std::shared_ptr<Material> VelvetMaterial::CreateMaterial(
        const PluginContext &ctx)
    {
        auto Kd = getColorTex(ctx, "Kd", RGBColor(0.3f));
        auto P1 = getFloatTex(ctx, "p1", -2.f);
        auto P2 = getFloatTex(ctx, "p2", 20.f);
        auto P3 = getFloatTex(ctx, "p3", 2.f);
        auto thickness = getFloatTex(ctx, "thickness", 0.1f);
        auto bumpMap = getBumpTex(ctx);
        // Biased per bounce throughput cap (0 = off). Optional firefly guard.
        const float energyCap = ctx.Params().FindOneFloat("energycap", 0.f);
        return std::make_shared<VelvetMaterial>(std::move(Kd), std::move(P1),
                                                std::move(P2), std::move(P3),
                                                std::move(thickness),
                                                std::move(bumpMap), energyCap);
    }

    LUX2_REGISTER_MATERIAL(VelvetMaterial, "velvet");

} // namespace lux2
