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

#include "tonemaps/reinhard.h"

#include "core/paramset.h"

#include <algorithm>
#include <cmath>

namespace lux2
{
    void ReinhardOp::Map(std::vector<XYZColor> &xyz,
                         int xRes, int yRes, float maxDisplayY) const
    {
        (void)maxDisplayY;
        const float a = .1f; // alpha parameter
        const size_t numPixels = size_t(xRes) * size_t(yRes);

        // World adaptation luminance is the geometric mean of positive Y.
        float Ywa = 0.f;
        size_t nPixels = 0;
        for (size_t i = 0; i < numPixels; ++i)
        {
            if (xyz[i].Y() > 0.f)
            {
                Ywa += std::log(std::max(xyz[i].Y(), 1e-6f));
                ++nPixels;
            }
        }
        Ywa = nPixels > 0 ? std::exp(Ywa / float(nPixels)) : 1.f;

        const float invB2 = m_burn > 0.f ? 1.f / (m_burn * m_burn) : 1e5f;
        const float scale = a / Ywa;
        const float preScale = scale * m_preScale;
        const float postScale = scale * m_postScale;

        for (size_t i = 0; i < numPixels; ++i)
        {
            const float ys = xyz[i].Y() * preScale;
            xyz[i] *= postScale * (1.f + ys * invB2) / (1.f + ys);
        }
    }

    std::unique_ptr<ToneMap> ReinhardOp::CreateToneMap(const ParamSet &ps)
    {
        return std::make_unique<ReinhardOp>(
            ps.FindOneFloat("prescale", 1.f),
            ps.FindOneFloat("postscale", 1.f),
            ps.FindOneFloat("burn", 7.f));
    }

    LUX2_REGISTER_TONEMAP(ReinhardOp, "reinhard");

} // namespace lux2
