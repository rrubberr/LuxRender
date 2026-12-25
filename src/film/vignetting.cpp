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

#include "film/vignetting.h"

#include "core/paramset.h"

#include <enoki/array.h>
#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

#include <cmath>

namespace lux2
{

    void VignettingEffect::ApplyRGB(std::vector<RGBColor> &rgb,
                                    const FilmEffectContext &ctx)
    {
        if (!Active())
            return;

        const int w = ctx.xCount, h = ctx.yCount;
        const float invXRes = 1.f / float(ctx.xRes);
        const float invYRes = 1.f / float(ctx.yRes);
        const float scale = m_scale;
        RGBColor *out = rgb.data();

        tbb::parallel_for(tbb::blocked_range<int>(0, h),
                          [&](const tbb::blocked_range<int> &rows)
                          {
                              for (int y = rows.begin(); y < rows.end(); ++y)
                              {
                                  // Full frame normalized coordinates.
                                  const float ny =
                                      (ctx.yStart + y) * invYRes - 0.5f;
                                  for (int x = 0; x < w; ++x)
                                  {
                                      const float nx =
                                          (ctx.xStart + x) * invXRes - 0.5f;
                                      const float t =
                                          std::sqrt(nx * nx + ny * ny);

                                      // Legacy: vWeight = luxrays::Lerp(
                                      // invNt, 1 - scale, 1); enoki::lerp
                                      // takes the parameter last.
                                      const float invNtOffset =
                                          1.f - std::fabs(t) * 1.42f;
                                      const float vWeight = enoki::lerp(
                                          1.f - scale, 1.f, invNtOffset);

                                      out[size_t(y) * w + x] *= vWeight;
                                  }
                              }
                          });
    }

    void VignettingEffect::SetParameterValue(luxComponentParameters param,
                                             double value)
    {
        switch (param)
        {
        case LUX_FILM_VIGNETTING_ENABLED:
            m_enabled = value != 0.f;
            break;
        case LUX_FILM_VIGNETTING_SCALE:
            m_scale = float(value);
            break;
        default:
            break;
        }
    }

    bool VignettingEffect::TryGetParameterValue(luxComponentParameters param,
                                                double &out) const
    {
        switch (param)
        {
        case LUX_FILM_VIGNETTING_ENABLED:
            out = m_enabled ? 1.0 : 0.0;
            return true;
        case LUX_FILM_VIGNETTING_SCALE:
            out = m_scale;
            return true;
        default:
            return false;
        }
    }

    std::unique_ptr<FilmEffect>
    VignettingEffect::CreateFilmEffect(const ParamSet &ps)
    {
        return std::make_unique<VignettingEffect>(
            ps.FindOneBool("vignetting_enabled", false),
            ps.FindOneFloat("vignetting_scale", 0.4f));
    }

    LUX2_REGISTER_FILM_EFFECT(VignettingEffect, "vignetting");

} // namespace lux2
