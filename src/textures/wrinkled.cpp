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

#include "textures/wrinkled.h"

#include "core/noise.h"
#include "core/paramset.h"
#include "core/register.h"
#include "textures/noise_bump.h"

namespace lux2
{
    FloatP WrinkledTexture::Evaluate(const DifferentialGeometryP &dg,
                                     const SpectrumWavelengthsP & /*sw*/,
                                     MaskP active) const
    {
        const Point3fP P = m_map.Map(dg, active);
        return noise::Turbulence(P, m_omega, m_octaves);
    }

    void WrinkledTexture::GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                                 FloatP *dv) const
    {
        GenericBumpDuv(
            [&](const DifferentialGeometryP &d) {
                return Evaluate(d, SpectrumWavelengthsP());
            },
            dg, du, dv);
    }

    std::shared_ptr<FloatTexture> WrinkledTexture::CreateFloatTexture(
        const PluginContext &ctx)
    {
        const ParamSet &p = ctx.Params();
        return std::make_shared<WrinkledTexture>(
            p.FindOneInt("octaves", 8), p.FindOneFloat("roughness", .5f),
            TextureMapping3D::FromParams(ctx.transform, p, ctx.geomXforms));
    }

    LUX2_REGISTER_FLOAT_TEXTURE(WrinkledTexture, "wrinkled");

} // namespace lux2
