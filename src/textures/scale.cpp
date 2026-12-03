/***************************************************************************
 *   Copyright (C) 1998-2026 by authors (see AUTHORS.txt)                  *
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

#include "textures/scale.h"

#include "core/dynload.h"
#include "core/paramset.h"
#include "core/register.h"
#include "core/color/color.h"

#include <memory>
#include <string>

namespace lux2
{

    namespace
    {
        // Resolve a named texture from a table, or build a constant float.
        std::shared_ptr<Texture<FloatP>> resolveFloat(
            const PluginContext &ctx, const char *name, float def)
        {
            const ParamSet &p = ctx.Params();
            const std::string ref = p.FindTexture(name);
            if (!ref.empty() && ctx.floatTextures)
            {
                auto it = ctx.floatTextures->find(ref);
                if (it != ctx.floatTextures->end())
                    return it->second;
            }
            return std::make_shared<ConstantTexture<FloatP>>(
                FloatP(p.FindOneFloat(name, def)));
        }

        // Resolve a named color texture from the color table, or a constant RGB.
        std::shared_ptr<Texture<FloatP>> resolveColor(
            const PluginContext &ctx, const char *name, const RGBColor &def)
        {
            const ParamSet &p = ctx.Params();
            const std::string ref = p.FindTexture(name);
            if (!ref.empty())
            {
                if (ctx.colorTextures)
                {
                    auto it = ctx.colorTextures->find(ref);
                    if (it != ctx.colorTextures->end())
                        return it->second;
                }
                if (ctx.floatTextures)
                {
                    auto it = ctx.floatTextures->find(ref);
                    if (it != ctx.floatTextures->end())
                        return it->second;
                }
            }
            const RGBColor rgb = p.FindOneRGBColor(name, def);
            return std::make_shared<ConstantColorTexture>(
                RGBColorP(FloatP(rgb.r()), FloatP(rgb.g()), FloatP(rgb.b())));
        }
    } // namespace

    std::shared_ptr<FloatTexture> ScaleTexture::CreateFloatTexture(
        const PluginContext &ctx)
    {
        auto t1 = resolveFloat(ctx, "tex1", 1.f);
        auto t2 = resolveFloat(ctx, "tex2", 1.f);
        return std::make_shared<ScaleTexture>(std::move(t1), std::move(t2));
    }

    std::shared_ptr<ColorTexture> ScaleTexture::CreateColorTexture(
        const PluginContext &ctx)
    {
        auto t1 = resolveColor(ctx, "tex1", RGBColor(1.f));
        auto t2 = resolveColor(ctx, "tex2", RGBColor(1.f));
        return std::make_shared<ScaleTexture>(std::move(t1), std::move(t2));
    }

    LUX2_REGISTER_FLOAT_TEXTURE(ScaleTexture, "scale");
    LUX2_REGISTER_COLOR_TEXTURE(ScaleTexture, "scale");

} // namespace lux2
