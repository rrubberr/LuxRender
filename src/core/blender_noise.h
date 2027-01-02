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

#ifndef LUX2_CORE_BLENDER_NOISE_H
#define LUX2_CORE_BLENDER_NOISE_H

// Blender's noise, unrelated to core/noise.h.

namespace lux2::blender
{
// Same order as legacy.
enum BlenderNoiseBasis
{
    BLENDER_ORIGINAL, ORIGINAL_PERLIN, IMPROVED_PERLIN,
    VORONOI_F1, VORONOI_F2, VORONOI_F3, VORONOI_F4, VORONOI_F2_F1,
    VORONOI_CRACKLE, CELL_NOISE
};

enum DistanceMetric
{
    ACTUAL_DISTANCE, DISTANCE_SQUARED, MANHATTAN, CHEBYCHEV, MINKOWSKI_HALF,
    MINKOWSKI_FOUR, MINKOWSKI
};

float BLI_gNoise(float noisesize, float x, float y, float z, int hard,
                 BlenderNoiseBasis basis);
float BLI_gTurbulence(float noisesize, float x, float y, float z, int oct,
                      int hard, BlenderNoiseBasis basis);

float mg_fBm(float x, float y, float z, float H, float lacunarity,
             float octaves, BlenderNoiseBasis basis);
float mg_MultiFractal(float x, float y, float z, float H, float lacunarity,
                      float octaves, BlenderNoiseBasis basis);
float mg_HeteroTerrain(float x, float y, float z, float H, float lacunarity,
                       float octaves, float offset, BlenderNoiseBasis basis);
float mg_HybridMultiFractal(float x, float y, float z, float H,
                            float lacunarity, float octaves, float offset,
                            float gain, BlenderNoiseBasis basis);
float mg_RidgedMultiFractal(float x, float y, float z, float H,
                            float lacunarity, float octaves, float offset,
                            float gain, BlenderNoiseBasis basis);
float mg_VLNoise(float x, float y, float z, float distortion,
                 BlenderNoiseBasis basis1, BlenderNoiseBasis basis2);

// da: 4 distances. pa: 4 feature points (12 floats).
void voronoi(float x, float y, float z, float *da, float *pa, float me,
             DistanceMetric metric);
void cellNoiseV(float x, float y, float z, float *ca);

} // namespace lux2::blender

#endif // LUX2_CORE_BLENDER_NOISE_H
