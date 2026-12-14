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

#ifndef LUX2_HDRIO_H
#define LUX2_HDRIO_H

#include "core/imageio/imagereader.h"
#include "core/color/spectrum.h"

#include <string>
#include <vector>

namespace lux2
{

    // Read a Radiance HDR (.hdr/.rgbe) file into a 3 channel FLOAT ImageData.
    bool ReadHdrImage(const std::string &name, ImageData *out);

    // Write an RGB crop region as a Radiance HDR file.
    bool WriteHdrImage(const std::string &name,
                       const std::vector<RGBColor> &pixels,
                       int xPixelCount, int yPixelCount,
                       int xResolution, int yResolution,
                       int xPixelStart, int yPixelStart);

} // namespace lux2

#endif // LUX2_HDRIO_H