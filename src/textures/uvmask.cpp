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

#include "textures/uvmask.h"

#include "core/dynload.h"
#include "core/material_util.h"
#include "core/paramset.h"
#include "core/register.h"

#include <enoki/array.h>

namespace lux2
{

    FloatP UVMaskFloatTexture::Evaluate(const DifferentialGeometryP &dg,
                                        const SpectrumWavelengthsP &sw,
                                        MaskP active) const
    {
        FloatP s, t;
        m_map.Map(dg, &s, &t);
        // Inside the unit square -> inner, otherwise outer.
        const MaskP inside = (s >= FloatP(0.f)) && (s <= FloatP(1.f)) &&
                             (t >= FloatP(0.f)) && (t <= FloatP(1.f));
        return select(inside, m_inner->Evaluate(dg, sw, active),
                      m_outer->Evaluate(dg, sw, active));
    }

    void UVMaskFloatTexture::GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                                    FloatP *dv) const
    {
        // Drop the `delta` argument.
        FloatP s, t, dsdu, dtdu, dsdv, dtdv;
        m_map.MapDuv(dg, &s, &t, &dsdu, &dtdu, &dsdv, &dtdv);
        const FloatP ds = dsdu + dsdv;
        const FloatP dt = dtdu + dtdv;

        *du = FloatP(0.f);
        *dv = FloatP(0.f);

        // s edge near s==0 (+) or s==1 (-).
        const MaskP sLo = enoki::abs(s) < ds;
        const MaskP sHi = enoki::abs(s - FloatP(1.f)) < ds;
        *du = select(sLo, *du + dsdu, *du);
        *dv = select(sLo, *dv + dsdv, *dv);
        *du = select(sHi && !sLo, *du - dsdu, *du);
        *dv = select(sHi && !sLo, *dv - dsdv, *dv);

        // t edge near t==0 (+) or t==1 (-).
        const MaskP tLo = enoki::abs(t) < dt;
        const MaskP tHi = enoki::abs(t - FloatP(1.f)) < dt;
        *du = select(tLo, *du + dtdu, *du);
        *dv = select(tLo, *dv + dtdv, *dv);
        *du = select(tHi && !tLo, *du - dtdu, *du);
        *dv = select(tHi && !tLo, *dv - dtdv, *dv);

        // Scale by the height step across the boundary (legacy /delta == 1).
        const FloatP d = m_inner->Evaluate(dg, SpectrumWavelengthsP()) -
                         m_outer->Evaluate(dg, SpectrumWavelengthsP());
        *du *= d;
        *dv *= d;
    }

    std::shared_ptr<FloatTexture> UVMaskFloatTexture::CreateFloatTexture(
        const PluginContext &ctx)
    {
        auto inner = getFloatTex(ctx, "innertex", 1.f);
        auto outer = getFloatTex(ctx, "outertex", 0.f);
        return std::make_shared<UVMaskFloatTexture>(
            TextureMapping2D::FromParams(ctx.transform, ctx.Params()),
            std::move(inner), std::move(outer));
    }

    LUX2_REGISTER_FLOAT_TEXTURE(UVMaskFloatTexture, "uvmask");

} // namespace lux2
