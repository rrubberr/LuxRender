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

#include "tonemaps/contrast.h"

#include "core/paramset.h"

#include <cmath>

namespace lux2
{
    void ContrastOp::Map(std::vector<XYZColor> &xyz,
                         int xRes, int yRes, float maxDisplayY) const
    {
        const size_t numPixels = size_t(xRes) * size_t(yRes);

        // World adaptation luminance is the geometric mean of positive Y.
        float Ywa = 0.f;
        size_t nPixels = 0;
        for (size_t i = 0; i < numPixels; ++i)
        {
            if (xyz[i].Y() <= 0.f)
                continue;
            Ywa += std::log(xyz[i].Y());
            ++nPixels;
        }
        Ywa = nPixels > 0 ? std::exp(Ywa / float(nPixels)) : 1.f;

        const float numerator =
            1.219f + std::pow(std::max(m_displayAdaptationY, 0.f), 0.4f);
        const float denominator = 1.219f + std::pow(Ywa, 0.4f);
        if (denominator <= 0.f || maxDisplayY <= 0.f)
            return;

        // Contrast preserving scale factor.
        const float s =
            std::pow(numerator / denominator, 2.5f) / maxDisplayY;
        if (!std::isfinite(s))
            return;

        for (size_t i = 0; i < numPixels; ++i)
            xyz[i] *= s;
    }

    std::unique_ptr<ToneMap> ContrastOp::CreateToneMap(const ParamSet &ps)
    {
        return std::make_unique<ContrastOp>(ps.FindOneFloat("ywa", 50.f));
    }

    LUX2_REGISTER_TONEMAP(ContrastOp, "contrast");

} // namespace lux2
