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

#include "textures/subtract.h"

#include "core/register.h"
#include "textures/combiner_util.h"

namespace lux2
{
    std::shared_ptr<FloatTexture> SubtractTexture::CreateFloatTexture(
        const PluginContext &ctx)
    {
        return std::make_shared<SubtractTexture>(
            combiner::resolveFloat(ctx, "tex1", 1.f),
            combiner::resolveFloat(ctx, "tex2", 1.f));
    }

    std::shared_ptr<ColorTexture> SubtractTexture::CreateColorTexture(
        const PluginContext &ctx)
    {
        return std::make_shared<SubtractTexture>(
            combiner::resolveColor(ctx, "tex1", RGBColor(1.f)),
            combiner::resolveColor(ctx, "tex2", RGBColor(1.f)));
    }

    LUX2_REGISTER_FLOAT_TEXTURE(SubtractTexture, "subtract");
    LUX2_REGISTER_COLOR_TEXTURE(SubtractTexture, "subtract");

} // namespace lux2
