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

 // Dade - sources imported from Blender with authors permission.
// Original code Copyright (C) 2001-2002 by NaN Holding BV.
// GNU General Public License, version 2 or any later version.

#ifndef LUX2_TEXTURES_BLENDER_TEXLIB_H
#define LUX2_TEXTURES_BLENDER_TEXLIB_H

// Scalar Blender texture kernels. BlenderTexture3D runs these once per lane.

#include "core/blender_noise.h"

namespace lux2::blender
{
// Tex::type (legacy numbering).
enum TexType
{
    TEX_NONE = 0, TEX_CLOUDS = 1, TEX_WOOD = 2, TEX_MARBLE = 3, TEX_MAGIC = 4,
    TEX_BLEND = 5, TEX_STUCCI = 6, TEX_NOISE = 7, TEX_MUSGRAVE = 11,
    TEX_VORONOI = 12, TEX_DISTNOISE = 13
};

// Tex::stype, one enum per texture kind.
enum ProgressionType
{
    TEX_LIN, TEX_QUAD, TEX_EASE, TEX_DIAG, TEX_SPHERE, TEX_HALO, TEX_RAD
};
enum CloudType { TEX_DEFAULT, TEX_COLOR };
enum BlenderMarbleType { TEX_SOFT, TEX_SHARP, TEX_SHARPER };
enum BlenderMusgraveType
{
    TEX_MULTIFRACTAL, TEX_RIDGED_MULTIFRACTAL, TEX_HYBRID_MULTIFRACTAL,
    TEX_FBM, TEX_HETERO_TERRAIN
};
enum BlenderStucciType { TEX_PLASTIC, TEX_WALL_IN, TEX_WALL_OUT };
enum BlenderWoodType { BANDS, RINGS, BANDNOISE, RINGNOISE };

// Tex::noisebasis2 for wood and marble.
enum BlenderNoiseShape { TEX_SIN, TEX_SAW, TEX_TRI };
// Tex::noisetype
enum NoiseHardness { TEX_NOISESOFT, TEX_NOISEPERL };
// Tex::flag
constexpr int TEX_FLIPBLEND = 2;
// multitex return value
constexpr int TEX_INT = 0;
constexpr int TEX_RGB = 1;

// Only the fields the ten wrappers set.
struct Tex
{
    int type = TEX_NONE, stype = 0, flag = 0;
    float bright = 1.f, contrast = 1.f;
    float rfac = 1.f, gfac = 1.f, bfac = 1.f;

    float noisesize = 0.f, turbul = 0.f;
    int noisedepth = 0, noisetype = TEX_NOISESOFT;
    // noisebasis2 is a BlenderNoiseShape (wood, marble) or a
    // BlenderNoiseBasis (distorted noise).
    int noisebasis = BLENDER_ORIGINAL, noisebasis2 = 0;

    // Musgrave
    float mg_H = 0.f, mg_lacunarity = 0.f, mg_octaves = 0.f, mg_offset = 0.f,
          mg_gain = 0.f;
    // Distorted noise amount, musgrave and voronoi output scale
    float dist_amount = 0.f, ns_outscale = 0.f;
    // Voronoi
    float vn_w1 = 0.f, vn_w2 = 0.f, vn_w3 = 0.f, vn_w4 = 0.f, vn_mexp = 0.f;
    int vn_distm = ACTUAL_DISTANCE, vn_coltype = 0;

    // Set by the voronoi and distorted noise wrappers, read by no kernel.
    float nabla = 0.f;
};

struct TexResult
{
    float tin = 0.f, tr = 0.f, tg = 0.f, tb = 0.f, ta = 0.f;
};

// Evaluate tex at texvec[3].
int multitex(const Tex &tex, const float *texvec, TexResult *texres);

} // namespace lux2::blender

#endif // LUX2_TEXTURES_BLENDER_TEXLIB_H
