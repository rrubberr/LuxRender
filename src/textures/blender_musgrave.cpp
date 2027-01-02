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

#include "textures/blender_musgrave.h"

#include "core/register.h"

namespace lux2
{

std::shared_ptr<FloatTexture>
BlenderMusgraveTexture::CreateFloatTexture(const PluginContext &ctx)
{
    const ParamSet &p = ctx.Params();
    blender::Tex tex = InitTex(ctx, blender::TEX_MUSGRAVE);
    tex.stype = GetMusgraveType(p.FindOneString("type", "multifractal"));
    tex.noisebasis =
        GetNoiseBasis(p.FindOneString("noisebasis", "blender_original"));
    tex.mg_H = p.FindOneFloat("h", 1.f);
    tex.mg_lacunarity = p.FindOneFloat("lacu", 2.f);
    tex.mg_octaves = p.FindOneFloat("octs", 2.f);
    tex.mg_gain = p.FindOneFloat("gain", 1.f);
    tex.mg_offset = p.FindOneFloat("offset", 1.f);
    tex.noisesize = p.FindOneFloat("noisesize", 0.25f);
    tex.ns_outscale = p.FindOneFloat("outscale", 1.f);
    return Make<BlenderMusgraveTexture>(ctx, tex);
}

LUX2_REGISTER_FLOAT_TEXTURE(BlenderMusgraveTexture, "blender_musgrave");

} // namespace lux2
