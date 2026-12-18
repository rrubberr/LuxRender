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

#ifndef LUX2_MATERIAL_UTIL_H
#define LUX2_MATERIAL_UTIL_H

#include "core/bump_util.h"
#include "core/color/color.h"
#include "core/dynload.h"
#include "core/math/math.h"
#include "core/paramset.h"
#include "core/texture.h"

#include <memory>
#include <string>

namespace lux2
{

    // Relative throughput bound when "energycap" < 0. A single
    // energy-conserving bounce cannot multiply radiance, so the sampling
    // estimator f = f_r * |cos| / pdf should satisfy |f| <= 1.
    constexpr float ENERGY_CAP_RELATIVE_K = 1.f;

    // Biased cap on throughput f, shared across materials via "energycap":
    //   energycap == 0 : off (default).
    //   energycap  > 0 : absolute channel luminance clamp on every lane.
    //   energycap  < 0 : relative clamp |f| <= ENERGY_CAP_RELATIVE_K, applied
    //                    only to the lanes set in `relativeLanes` and only
    //                    when `allowRelative` is true.
    inline SWCSpectrumP applyEnergyCap(const SWCSpectrumP &f, float energyCap,
                                       MaskP relativeLanes = MaskP(true),
                                       bool allowRelative = true)
    {
        if (energyCap == 0.f)
            return f;
        if (energyCap > 0.f)
        {
            const FloatP cap(energyCap);
            const FloatP mag = abs(f);
            const MaskP hot = mag > cap;
            return select(hot, f * (cap / max(mag, EPS_DENOM)), f);
        }
        // Relative mode.
        if (!allowRelative)
            return f;
        const FloatP cap(ENERGY_CAP_RELATIVE_K);
        const FloatP mag = abs(f);
        const MaskP hot = (mag > cap) && relativeLanes;
        return select(hot, f * (cap / max(mag, EPS_DENOM)), f);
    }

    // Resolve a named float texture or fall back to constant.
    inline std::shared_ptr<FloatTexture> getFloatTex(const PluginContext &ctx,
                                                     const char *name,
                                                     float def)
    {
        const ParamSet &params = ctx.Params();
        const std::string texName = params.FindTexture(name);
        if (!texName.empty() && ctx.floatTextures)
        {
            auto it = ctx.floatTextures->find(texName);
            if (it != ctx.floatTextures->end())
                return it->second;
        }
        const float v = params.FindOneFloat(name, def);
        return std::make_shared<ConstantTexture<FloatP>>(FloatP(v));
    }

    // Resolve a named bump texture (normalmap or scalar height map).
    inline std::shared_ptr<FloatTexture> getBumpTex(const PluginContext &ctx,
                                                    const char *name = "bumpmap")
    {
        const std::string texName = ctx.Params().FindTexture(name);
        if (!texName.empty() && ctx.floatTextures)
        {
            auto it = ctx.floatTextures->find(texName);
            if (it != ctx.floatTextures->end())
                return it->second;
        }
        return nullptr;
    }

    // Resolve a named color texture or fall back to constant RGB.
    inline std::shared_ptr<ColorTexture> getColorTex(const PluginContext &ctx,
                                                     const char *name,
                                                     const RGBColor &def)
    {
        const ParamSet &params = ctx.Params();
        const std::string texName = params.FindTexture(name);
        if (!texName.empty() && ctx.colorTextures)
        {
            auto it = ctx.colorTextures->find(texName);
            if (it != ctx.colorTextures->end())
                return it->second;
        }
        const RGBColor rgb = params.FindOneRGBColor(name, def);
        return std::make_shared<ConstantColorTexture>(
            RGBColorP(FloatP(rgb.r()), FloatP(rgb.g()), FloatP(rgb.b())));
    }

    // Resolve a named material reference (mix, glossycoating, ...).
    inline std::shared_ptr<Material> getNamedMaterial(const PluginContext &ctx,
                                                      const char *name)
    {
        const std::string matName =
            ctx.Params().FindOneString(name, std::string());
        if (matName.empty())
            return nullptr;
        // Instantiate a not yet built named material.
        if (ctx.resolveNamedMaterial)
            return ctx.resolveNamedMaterial(matName);
        if (ctx.namedMaterials)
        {
            auto it = ctx.namedMaterials->find(matName);
            if (it != ctx.namedMaterials->end())
                return it->second;
        }
        return nullptr;
    }

    // Resolve a named fresnel texture or fall back to a constant eta with
    // k == 0 (model Auto).
    inline std::shared_ptr<FresnelTexture> getFresnelTex(
        const PluginContext &ctx, const char *name, float def)
    {
        const ParamSet &params = ctx.Params();
        const std::string texName = params.FindTexture(name);
        if (!texName.empty() && ctx.fresnelTextures)
        {
            auto it = ctx.fresnelTextures->find(texName);
            if (it != ctx.fresnelTextures->end())
                return it->second;
        }
        const float v = params.FindOneFloat(name, def);
        FresnelGeneralP fg;
        fg.eta = FloatP(v);
        fg.k = FloatP(0.f);
        fg.model = FresnelModel::Auto;
        return std::make_shared<ConstantTexture<FresnelGeneralP>>(fg);
    }

} // namespace lux2

#endif // LUX2_MATERIAL_UTIL_H
