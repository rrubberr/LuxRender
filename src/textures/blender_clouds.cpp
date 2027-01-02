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

#include "textures/blender_clouds.h"

#include "core/register.h"

namespace lux2
{

std::shared_ptr<FloatTexture>
BlenderCloudsTexture::CreateFloatTexture(const PluginContext &ctx)
{
    const ParamSet &p = ctx.Params();
    blender::Tex tex = InitTex(ctx, blender::TEX_CLOUDS);
    tex.stype = GetCloudType(p.FindOneString("type", "default"));
    tex.noisetype = GetNoiseType(p.FindOneString("noisetype", "soft_noise"));
    tex.noisebasis =
        GetNoiseBasis(p.FindOneString("noisebasis", "blender_original"));
    tex.noisesize = p.FindOneFloat("noisesize", 0.25f);
    tex.noisedepth = p.FindOneInt("noisedepth", 2);
    return Make<BlenderCloudsTexture>(ctx, tex);
}

LUX2_REGISTER_FLOAT_TEXTURE(BlenderCloudsTexture, "blender_clouds");

} // namespace lux2
