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

#include "materials/mirror.h"

#include "core/bsdf_util.h"
#include "core/dynload.h"
#include "core/material_util.h"
#include "core/math/math.h"
#include "core/paramset.h"
#include "core/register.h"

#include <enoki/array.h>

namespace lux2
{

    namespace
    {
        // Thin film interference on reflection where
        // f *= cos^2(4*pi*film/lambda * sqrt(filmindex^2 - sin^2 theta) + pi).
        inline FloatP filmPhase(const FloatP &film, const FloatP &filmindex,
                                const FloatP &sinTheta2, const FloatP &lambdaNm)
        {
            const FloatP s =
                sqrt(max(filmindex * filmindex - sinTheta2, FloatP(0.f)));
            const FloatP pd =
                fmadd(FloatP(4.f) * PI * film / lambdaNm, s, FloatP(PI));
            const FloatP c = cos(pd);
            return c * c;
        }
    } // namespace

    void MirrorMaterial::SampleF(const SpectrumWavelengthsP &sw,
                                 const Vector3fP &wo,
                                 const DifferentialGeometryP &dg,
                                 const FloatP &, const FloatP &,
                                 const FloatP &, BSDFSampleP *sample,
                                 TransportMode mode, uint32_t typeMask,
                                 MaskP active) const
    {
        if (none(active))
            return;

        // Legacy SpecularReflection::SampleF computes the perfect specular
        // direction in the local frame as (-wo.x, -wo.y, wo.z).
        const FloatP cosi = dot(wo, dg.n);
        const Vector3fP n(dg.n.x(), dg.n.y(), dg.n.z());
        const Vector3fP wi = fmadd(n, FloatP(2.f) * cosi, wo * (-FloatP(1.f)));

        // lordcrc's clamp where Kr is [0,1] to avoid >1 reflection.
        const SWCSpectrumP R = min(m_Kr->Evaluate(dg, sw, active), FloatP(1.f));

        // FresnelNoOp evaluates to 1 so the folded multiplier is R, optionally
        // modulated by thinfilm interference when film > 0.
        const FloatP sini2 = max(FloatP(1.f) - cosi * cosi, FloatP(0.f));
        const FloatP film = m_film->Evaluate(dg, sw, active);
        const FloatP filmindex = m_filmindex->Evaluate(dg, sw, active);
        const MaskP hasFilm = film > FloatP(0.f);

        SWCSpectrumP f = R;
        if (any(hasFilm))
        {
            const FloatP ph = filmPhase(film, filmindex, sini2, sw.w);
            f = select(hasFilm, R * ph, R);
        }

        // A single delta lobe reports pdf = 1 at the BxDF level; with no
        // MultiBSDF wrapper there is no mixture weight so it stays 1.
        const FloatP pdf = FloatP(1.f);

        // Legacy SingleBSDF side test against the geometric normal with a
        // grazing epsilon. A BRDF requires st > 0; st < 0 (back side) or a
        // grazing st == 0 kills the lane.
        const FloatP st = sideTest(wo, wi, dg);
        const MaskP ok = active && (st > FloatP(0.f)) &&
                         ((typeMask & uint32_t(BSDFType::SpecularReflection)) != 0u);

        // Legacy applies the ng Jacobian only when reverse=false
        // (Importance); the eye path (Radiance) skips it.
        f = select(ok, f * modeJacobian(mode, st), SWCSpectrumP(0.f));

        enoki::masked(sample->wi, active) = wi;
        enoki::masked(sample->f, active) = f;
        enoki::masked(sample->pdf, active) = select(ok, pdf, FloatP(0.f));
        enoki::masked(sample->eta, active) = FloatP(1.f);
        enoki::masked(sample->sampledType, active) =
            UInt32P(uint32_t(BSDFType::SpecularReflection));
        enoki::masked(sample->specular, active) = MaskP(true);
    }

    void MirrorMaterial::Eval(const SpectrumWavelengthsP &, const Vector3fP &,
                              const Vector3fP &, const DifferentialGeometryP &,
                              TransportMode, BSDFEvalP *out,
                              uint32_t, MaskP active) const
    {
        if (none(active))
            return;

        // Legacy SpecularReflection::F() is empty so a mirror contributes
        // exactly zero to NEE.
        enoki::masked(out->f, active) = SWCSpectrumP(0.f);
        enoki::masked(out->pdf, active) = FloatP(0.f);
        enoki::masked(out->pdfRev, active) = FloatP(0.f);
    }

    std::shared_ptr<Material> MirrorMaterial::CreateMaterial(
        const PluginContext &ctx)
    {
        auto Kr = getColorTex(ctx, "Kr", RGBColor(1.f));
        // Thin film thickness in nanometers.
        auto film = getFloatTex(ctx, "film", 0.f);
        // Thin film index of refraction.
        auto filmindex = getFloatTex(ctx, "filmindex", 1.5f);

        return std::make_shared<MirrorMaterial>(std::move(Kr),
                                                std::move(film),
                                                std::move(filmindex));
    }

    LUX2_REGISTER_MATERIAL(MirrorMaterial, "mirror");

} // namespace lux2
