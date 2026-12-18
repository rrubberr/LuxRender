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

 #include "materials/doubleside.h"

#include "core/dynload.h"
#include "core/material_util.h"
#include "core/math/math.h"
#include "core/register.h"

#include <enoki/array.h>

namespace lux2
{

    namespace
    {
        // Legacy DoubleSideMaterial negates dg.nn (and the isect geometric
        // normal) to "fool" a sub-material into the opposite facing. lux2 has
        // no GetShadingGeometry hook, so we negate the already-shaded frame's
        // n/ng only; dp_ds/dp_dt are left untouched (documented tangent gap).
        inline DifferentialGeometryP flipDG(const DifferentialGeometryP &dg)
        {
            DifferentialGeometryP f = dg;
            f.n = -dg.n;
            f.ng = -dg.ng;
            return f;
        }
    } // namespace

    void DoubleSideMaterial::SampleF(const SpectrumWavelengthsP &sw,
                                     const Vector3fP &wo,
                                     const DifferentialGeometryP &dg,
                                     const FloatP &u0, const FloatP &u1,
                                     const FloatP &u2, BSDFSampleP *sample,
                                     TransportMode mode, uint32_t typeMask,
                                     MaskP active) const
    {
        if (none(active))
            return;

        // Legacy: into = Dot(wo, ng) > 0 against the true geometric normal.
        const MaskP into = dot(wo, dg.ng) > FloatP(0.f);
        const DifferentialGeometryP dgFront =
            m_useFrontForFront ? dg : flipDG(dg);
        const DifferentialGeometryP dgBack =
            m_useFrontForBack ? flipDG(dg) : dg;

        const BSDF *bf = m_frontMat->GetBSDF(dgFront);
        const BSDF *bb = m_backMat->GetBSDF(dgBack);

        // Disjoint masks cover all of active; each lane is written once.
        bf->SampleF(sw, wo, dgFront, u0, u1, u2, sample, mode, typeMask,
                    active && into);
        bb->SampleF(sw, wo, dgBack, u0, u1, u2, sample, mode, typeMask,
                    active && (!into));
    }

    FloatP DoubleSideMaterial::Pdf(const SpectrumWavelengthsP &sw,
                                   const Vector3fP &wi, const Vector3fP &wo,
                                   const DifferentialGeometryP &dg,
                                   uint32_t typeMask, TransportMode mode,
                                   MaskP active) const
    {
        if (none(active))
            return FloatP(0.f);

        const MaskP into = dot(wo, dg.ng) > FloatP(0.f);
        const DifferentialGeometryP dgFront =
            m_useFrontForFront ? dg : flipDG(dg);
        const DifferentialGeometryP dgBack =
            m_useFrontForBack ? flipDG(dg) : dg;

        const BSDF *bf = m_frontMat->GetBSDF(dgFront);
        const BSDF *bb = m_backMat->GetBSDF(dgBack);

        const FloatP pf =
            bf->Pdf(sw, wi, wo, dgFront, typeMask, mode, active && into);
        const FloatP pb =
            bb->Pdf(sw, wi, wo, dgBack, typeMask, mode, active && (!into));
        return select(active, select(into, pf, pb), FloatP(0.f));
    }

    void DoubleSideMaterial::Eval(const SpectrumWavelengthsP &sw,
                                  const Vector3fP &wi, const Vector3fP &wo,
                                  const DifferentialGeometryP &dg,
                                  TransportMode mode, BSDFEvalP *out,
                                  uint32_t typeMask, MaskP active) const
    {
        if (none(active))
            return;

        // Legacy F routes on woW; in NEE woW is the light direction, which is
        // lux2 Eval's wi slot (§2 argument-swap trap). No transmission here, so
        // wi and wo share a side on every surviving lane.
        const MaskP into = dot(wi, dg.ng) > FloatP(0.f);
        const DifferentialGeometryP dgFront =
            m_useFrontForFront ? dg : flipDG(dg);
        const DifferentialGeometryP dgBack =
            m_useFrontForBack ? flipDG(dg) : dg;

        const BSDF *bf = m_frontMat->GetBSDF(dgFront);
        const BSDF *bb = m_backMat->GetBSDF(dgBack);

        bf->Eval(sw, wi, wo, dgFront, mode, out, typeMask, active && into);
        bb->Eval(sw, wi, wo, dgBack, mode, out, typeMask, active && (!into));
    }

    void DoubleSideMaterial::ApplyBump(DifferentialGeometryP *dg,
                                       MaskP active) const
    {
        if (none(active))
            return;

        // Side test without wo: entering == legacy Dot(wo, ng) > 0.
        const MaskP into = dg->entering;

        // TODO: single sided bump only!
        const BSDF *bf = m_frontMat->GetBSDF(*dg);
        bf->ApplyBump(dg, active && into);
    }

    std::shared_ptr<Material>
    DoubleSideMaterial::CreateMaterial(const PluginContext &ctx)
    {
        auto front = getNamedMaterial(ctx, "frontnamedmaterial");
        if (!front)
        {
            LOG(LUX_ERROR, LUX_BADTOKEN)
                << "Front side material of the doubleside is incorrect";
            return nullptr;
        }
        auto back = getNamedMaterial(ctx, "backnamedmaterial");
        if (!back)
        {
            LOG(LUX_ERROR, LUX_BADTOKEN)
                << "Back side material of the doubleside is incorrect";
            return nullptr;
        }
        const bool useFrontForFront =
            ctx.Params().FindOneBool("usefrontforfront", true);
        const bool useFrontForBack =
            ctx.Params().FindOneBool("usefrontforback", true);
        return std::make_shared<DoubleSideMaterial>(
            std::move(front), std::move(back), useFrontForFront,
            useFrontForBack);
    }

    LUX2_REGISTER_MATERIAL(DoubleSideMaterial, "doubleside");

} // namespace lux2