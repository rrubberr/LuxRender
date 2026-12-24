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

#include "tonemaps/maxwhite.h"

#include "core/paramset.h"

#include <algorithm>

namespace lux2
{
    void MaxWhiteOp::Map(std::vector<XYZColor> &xyz,
                         int xRes, int yRes, float maxDisplayY) const
    {
        (void)maxDisplayY;
        const size_t numPixels = size_t(xRes) * size_t(yRes);

        // Maximum luminance of all pixels.
        float maxY = 0.f;
        for (size_t i = 0; i < numPixels; ++i)
            maxY = std::max(maxY, xyz[i].Y());
        if (maxY <= 0.f)
            return;

        const float s = 1.f / maxY;
        for (size_t i = 0; i < numPixels; ++i)
            xyz[i] *= s;
    }

    std::unique_ptr<ToneMap> MaxWhiteOp::CreateToneMap(const ParamSet &ps)
    {
        return std::make_unique<MaxWhiteOp>();
    }

    LUX2_REGISTER_TONEMAP(MaxWhiteOp, "maxwhite");

} // namespace lux2
