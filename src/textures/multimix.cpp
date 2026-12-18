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

#include "textures/multimix.h"

#include "core/dynload.h"
#include "core/paramset.h"
#include "core/register.h"
#include "core/color/color.h"
#include "textures/constant.h"

#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace lux2
{

    namespace
    {
        // Resolve tex1..texN from the tables, falling back to a constant.
        std::vector<std::shared_ptr<Texture<FloatP>>> resolveTextures(
            const PluginContext &ctx, size_t n, bool color, float fdef,
            const RGBColor &cdef)
        {
            const ParamSet &p = ctx.Params();
            std::vector<std::shared_ptr<Texture<FloatP>>> out;
            out.reserve(n);
            for (size_t i = 0; i < n; ++i)
            {
                std::ostringstream ss;
                ss << "tex" << (i + 1);
                const std::string name = ss.str();
                const std::string ref = p.FindTexture(name);
                if (!ref.empty())
                {
                    // Color slots accept a color or float texture; float slots
                    // accept only a float texture.
                    if (color && ctx.colorTextures)
                    {
                        auto it = ctx.colorTextures->find(ref);
                        if (it != ctx.colorTextures->end())
                        {
                            out.push_back(it->second);
                            continue;
                        }
                    }
                    if (ctx.floatTextures)
                    {
                        auto it = ctx.floatTextures->find(ref);
                        if (it != ctx.floatTextures->end())
                        {
                            out.push_back(it->second);
                            continue;
                        }
                    }
                }
                if (color)
                {
                    const RGBColor rgb = p.FindOneRGBColor(name, cdef);
                    out.push_back(std::make_shared<ConstantColorTexture>(
                        RGBColorP(FloatP(rgb.r()), FloatP(rgb.g()),
                                  FloatP(rgb.b()))));
                }
                else
                {
                    out.push_back(std::make_shared<ConstantTexture<FloatP>>(
                        FloatP(p.FindOneFloat(name, fdef))));
                }
            }
            return out;
        }
    } // namespace

    std::shared_ptr<FloatTexture> MultiMixTexture::CreateFloatTexture(
        const PluginContext &ctx)
    {
        std::uint32_t n = 0;
        const float *w = ctx.Params().FindFloat("weights", &n);
        if (!w || n == 0)
            return std::make_shared<ConstantTexture<FloatP>>(FloatP(0.f));

        std::vector<float> weights(w, w + n);
        auto tex = resolveTextures(ctx, n, /*color=*/false, 0.f, RGBColor(0.f));
        return std::make_shared<MultiMixTexture>(std::move(weights),
                                                 std::move(tex));
    }

    std::shared_ptr<ColorTexture> MultiMixTexture::CreateColorTexture(
        const PluginContext &ctx)
    {
        std::uint32_t n = 0;
        const float *w = ctx.Params().FindFloat("weights", &n);
        if (!w || n == 0)
            return std::make_shared<ConstantColorTexture>(RGBColorP(
                FloatP(0.f), FloatP(0.f), FloatP(0.f)));

        std::vector<float> weights(w, w + n);
        auto tex = resolveTextures(ctx, n, /*color=*/true, 0.f, RGBColor(0.f));
        return std::make_shared<MultiMixTexture>(std::move(weights),
                                                 std::move(tex));
    }

    LUX2_REGISTER_FLOAT_TEXTURE(MultiMixTexture, "multimix");
    LUX2_REGISTER_COLOR_TEXTURE(MultiMixTexture, "multimix");

} // namespace lux2
