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

#include "textures/blender_distortednoise.h"

#include "core/register.h"

namespace lux2
{

std::shared_ptr<FloatTexture>
BlenderDistortedNoiseTexture::CreateFloatTexture(const PluginContext &ctx)
{
    const ParamSet &p = ctx.Params();
    blender::Tex tex = InitTex(ctx, blender::TEX_DISTNOISE);
    // Legacy "type" selects the distorting basis.
    tex.noisebasis2 =
        GetNoiseBasis(p.FindOneString("type", "blender_original"));
    tex.noisebasis =
        GetNoiseBasis(p.FindOneString("noisebasis", "blender_original"));
    tex.noisesize = p.FindOneFloat("noisesize", 0.25f);
    tex.dist_amount = p.FindOneFloat("distamount", 1.f);
    // nabla is recorded but no kernel reads it.
    tex.nabla = p.FindOneFloat("nabla", 0.025f);
    return Make<BlenderDistortedNoiseTexture>(ctx, tex);
}

LUX2_REGISTER_FLOAT_TEXTURE(BlenderDistortedNoiseTexture,
                            "blender_distortednoise");

} // namespace lux2
