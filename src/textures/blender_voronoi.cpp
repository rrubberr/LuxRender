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

#include "textures/blender_voronoi.h"

#include "core/register.h"

namespace lux2
{

std::shared_ptr<FloatTexture>
BlenderVoronoiTexture::CreateFloatTexture(const PluginContext &ctx)
{
    const ParamSet &p = ctx.Params();
    blender::Tex tex = InitTex(ctx, blender::TEX_VORONOI);
    tex.vn_distm =
        GetVoronoiType(p.FindOneString("distmetric", "actual_distance"));
    tex.vn_coltype = p.FindOneInt("coltype", 0);
    tex.vn_mexp = p.FindOneFloat("minkovsky_exp", 2.5f);
    tex.ns_outscale = p.FindOneFloat("outscale", 1.f);
    tex.noisesize = p.FindOneFloat("noisesize", 0.25f);
    // nabla is recorded but no kernel reads it, as in legacy.
    tex.nabla = p.FindOneFloat("nabla", 0.025f);
    tex.vn_w1 = p.FindOneFloat("w1", 1.f);
    tex.vn_w2 = p.FindOneFloat("w2", 0.f);
    tex.vn_w3 = p.FindOneFloat("w3", 0.f);
    tex.vn_w4 = p.FindOneFloat("w4", 0.f);
    return Make<BlenderVoronoiTexture>(ctx, tex);
}

LUX2_REGISTER_FLOAT_TEXTURE(BlenderVoronoiTexture, "blender_voronoi");

} // namespace lux2
