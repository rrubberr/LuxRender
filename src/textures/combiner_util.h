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

#ifndef LUX2_TEXTURES_COMBINER_UTIL_H
#define LUX2_TEXTURES_COMBINER_UTIL_H

#include "core/paramset.h"
#include "core/color/color.h"
#include "core/texture.h"
#include "textures/constant.h"

#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace lux2
{
    namespace combiner
    {
        // Resolve a named float texture defaulting to a constant fdef.
        inline std::shared_ptr<Texture<FloatP>> resolveFloat(
            const PluginContext &ctx, const char *name, float fdef)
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
                FloatP(p.FindOneFloat(name, fdef)));
        }

        // Resolve a named color texture or a constant RGB.
        inline std::shared_ptr<Texture<FloatP>> resolveColor(
            const PluginContext &ctx, const char *name, const RGBColor &cdef)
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
            const RGBColor rgb = p.FindOneRGBColor(name, cdef);
            return std::make_shared<ConstantColorTexture>(
                RGBColorP(FloatP(rgb.r()), FloatP(rgb.g()), FloatP(rgb.b())));
        }

        // Resolve tex1..texN. Color slots accept a color or float texture;
        // float slots accept only a float texture.
        inline std::vector<std::shared_ptr<Texture<FloatP>>> resolveTextures(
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
    } // namespace combiner
} // namespace lux2

#endif // LUX2_TEXTURES_COMBINER_UTIL_H
