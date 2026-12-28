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

#include "textures/colordepth.h"

#include "core/dynload.h"
#include "core/material_util.h"
#include "core/paramset.h"
#include "core/register.h"

#include <algorithm>
#include <enoki/array.h>

namespace lux2
{
    SWCSpectrumP ColorDepthTexture::Evaluate(const DifferentialGeometryP &dg,
                                             const SpectrumWavelengthsP &sw,
                                             MaskP active) const
    {
        // Legacy Ln(color->Evaluate(sw, dg).Clamp(1e-9f, 1.f)) / d.
        const FloatP c = m_color->Evaluate(dg, sw, active);
        return enoki::log(clamp(c, FloatP(1e-9f), FloatP(1.f))) / FloatP(m_d);
    }

    std::shared_ptr<ColorTexture> ColorDepthTexture::CreateColorTexture(
        const PluginContext &ctx)
    {
        return std::make_shared<ColorDepthTexture>(
            ctx.Params().FindOneFloat("depth", 1.f),
            getColorTex(ctx, "Kt", RGBColor(0.f)));
    }

    LUX2_REGISTER_COLOR_TEXTURE(ColorDepthTexture, "colordepth");

} // namespace lux2
