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

#ifndef LUX2_TEXTURES_DENSITYGRID_H
#define LUX2_TEXTURES_DENSITYGRID_H

#include "core/math/transform.h"
#include "core/texture.h"
#include "core/volumefield.h"

#include <memory>

namespace lux2
{
    // If `tex` is a densitygrid, expose its field and world->texture transform.
    bool GetDensityGrid(const std::shared_ptr<Texture<FloatP>> &tex,
                        const GridField **outGrid, const Transform **outW2T);

} // namespace lux2

#endif // LUX2_TEXTURES_DENSITYGRID_H
