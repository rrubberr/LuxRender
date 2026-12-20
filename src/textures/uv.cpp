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

#include "textures/uv.h"

#include "core/color/color.h"
#include "core/dynload.h"
#include "core/paramset.h"
#include "core/register.h"

#include <enoki/array.h>

namespace lux2
{

    SWCSpectrumP UVTexture::Evaluate(const DifferentialGeometryP &dg,
                                     const SpectrumWavelengthsP &sw,
                                     MaskP) const
    {
        FloatP s, t;
        m_map.Map(dg, &s, &t);
        // r = fract(s), g = fract(t), b = 0.
        const RGBColorP rgb(s - enoki::floor(s), t - enoki::floor(t),
                            FloatP(0.f));
        return RGBToSmitsSPD(rgb, sw, false);
    }

    void UVTexture::GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                           FloatP *dv) const
    {
        FloatP s, t, dsdu, dtdu, dsdv, dtdv;
        m_map.MapDuv(dg, &s, &t, &dsdu, &dtdu, &dsdv, &dtdv);
        *du = dsdu + dtdu;
        *dv = dsdv + dtdv;
    }

    std::shared_ptr<ColorTexture> UVTexture::CreateColorTexture(
        const PluginContext &ctx)
    {
        return std::make_shared<UVTexture>(
            TextureMapping2D::FromParams(ctx.transform, ctx.Params()));
    }

    LUX2_REGISTER_COLOR_TEXTURE(UVTexture, "uv");

} // namespace lux2
