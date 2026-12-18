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

#include "materials/scatter.h"

#include "core/dynload.h"
#include "core/material_util.h"
#include "core/math/math.h"
#include "core/phase.h"
#include "core/register.h"

#include <enoki/array.h>

namespace lux2
{

    void ScatterMaterial::coefficients(const DifferentialGeometryP &dg,
                                       const SpectrumWavelengthsP &sw,
                                       MaskP active, SWCSpectrumP *R,
                                       FloatP *k) const
    {
        // Legacy ScatterMaterial::GetBSDF evaluates Kd with NO clamp (unlike
        // matte). g is clamped to [-1,1] before deriving Schlick k.
        *R = m_Kd->Evaluate(dg, sw, active);
        const FloatP g = enoki::clamp(m_g->Evaluate(dg, sw, active),
                                      FloatP(-1.f), FloatP(1.f));
        // Legacy SchlickScatter ctor: k = g * (1.55 - 0.55 * g^2).
        *k = g * (FloatP(1.55f) - FloatP(0.55f) * g * g);
    }

    void ScatterMaterial::SampleF(const SpectrumWavelengthsP &sw,
                                  const Vector3fP &wo,
                                  const DifferentialGeometryP &dg,
                                  const FloatP &u0, const FloatP &u1,
                                  const FloatP &, BSDFSampleP *sample,
                                  TransportMode mode, uint32_t typeMask,
                                  MaskP active) const
    {
        (void)mode; // legacy SchlickScatter ignores reverse
        if (none(active))
            return;

        SWCSpectrumP R;
        FloatP k;
        coefficients(dg, sw, active, &R, &k);

        // Schlick sample about the propagation direction.
        Vector3fP wi(FloatP(0.f));
        FloatP pdf(FloatP(0.f));
        SchlickSample(k, wo, u0, u1, &wi, &pdf);

        // phase/pdf cancel to R (legacy *f_ = R).
        const SWCSpectrumP f = R;

        // No side test / hemisphere.
        const MaskP ok = active && (pdf > FloatP(0.f)) &&
                         ((typeMask & uint32_t(BSDFType::DiffuseReflection)) != 0u);

        enoki::masked(sample->wi, active) = wi;
        enoki::masked(sample->f, active) =
            applyEnergyCap(select(ok, f, SWCSpectrumP(0.f)), m_energyCap);
        enoki::masked(sample->pdf, active) = select(ok, pdf, FloatP(0.f));
        enoki::masked(sample->eta, active) = FloatP(1.f);
        enoki::masked(sample->sampledType, active) =
            UInt32P(uint32_t(BSDFType::DiffuseReflection));
        enoki::masked(sample->specular, active) = MaskP(false);
    }

    FloatP ScatterMaterial::Pdf(const SpectrumWavelengthsP &sw,
                                const Vector3fP &wi, const Vector3fP &wo,
                                const DifferentialGeometryP &dg,
                                uint32_t typeMask, TransportMode,
                                MaskP active) const
    {
        if (none(active))
            return FloatP(0.f);

        SWCSpectrumP R;
        FloatP k;
        coefficients(dg, sw, active, &R, &k);

        const FloatP pdf = SchlickPdf(k, wo, wi);
        const bool diffuse =
            (typeMask & uint32_t(BSDFType::DiffuseReflection)) != 0u;
        return diffuse ? select(active, pdf, FloatP(0.f)) : FloatP(0.f);
    }

    void ScatterMaterial::Eval(const SpectrumWavelengthsP &sw,
                               const Vector3fP &wi, const Vector3fP &wo,
                               const DifferentialGeometryP &dg,
                               TransportMode mode, BSDFEvalP *out,
                               uint32_t typeMask, MaskP active) const
    {
        (void)mode; // legacy SchlickScatter::F ignores reverse
        if (none(active))
            return;

        SWCSpectrumP R;
        FloatP k;
        coefficients(dg, sw, active, &R, &k);

        // Legacy F returns the raw phase value R * (1-k^2)/((1+k*Dot)^2*4pi).
        const FloatP phase = SchlickPdf(k, wo, wi);
        const SWCSpectrumP f = R * phase;

        const bool diffuse =
            (typeMask & uint32_t(BSDFType::DiffuseReflection)) != 0u;
        const MaskP ok = active && diffuse;

        enoki::masked(out->f, active) =
            applyEnergyCap(select(ok, f, SWCSpectrumP(0.f)), m_energyCap);
        // Solid angle phase densities for MIS where Schlick is symmetric.
        enoki::masked(out->pdf, active) = select(ok, phase, FloatP(0.f));
        enoki::masked(out->pdfRev, active) = select(ok, phase, FloatP(0.f));
    }

    std::shared_ptr<Material> ScatterMaterial::CreateMaterial(
        const PluginContext &ctx)
    {
        auto Kd = getColorTex(ctx, "Kd", RGBColor(0.9f));
        auto g = getFloatTex(ctx, "g", 0.f);
        auto bumpMap = getBumpTex(ctx);
        // Biased per bounce throughput cap (0 = off). Optional firefly guard.
        const float energyCap = ctx.Params().FindOneFloat("energycap", 0.f);
        return std::make_shared<ScatterMaterial>(std::move(Kd), std::move(g),
                                                 std::move(bumpMap), energyCap);
    }

    LUX2_REGISTER_MATERIAL(ScatterMaterial, "scatter");

} // namespace lux2
