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

#ifndef LUX2_TEXTURES_BLENDER_DISTORTEDNOISE_H
#define LUX2_TEXTURES_BLENDER_DISTORTEDNOISE_H

#include "textures/blender_base.h"

namespace lux2
{

// Legacy BlenderDistortedNoiseTexture3D is one noise basis sampling a point
// distorted by another.
class BlenderDistortedNoiseTexture : public BlenderTexture3D
{
  public:
    using BlenderTexture3D::BlenderTexture3D;

    static std::shared_ptr<FloatTexture>
    CreateFloatTexture(const PluginContext &ctx);
};

} // namespace lux2

#endif // LUX2_TEXTURES_BLENDER_DISTORTEDNOISE_H
