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

#include "film/aberration.h"

#include "core/paramset.h"

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

#include <algorithm>
#include <cmath>

namespace lux2
{
    namespace
    {
        // Bilinear sample of a w*h RGB grid at (x, y) clamped at borders.
        RGBColor BilinearSampleRGB(const std::vector<RGBColor> &pixels,
                                   int w, int h, float x, float y)
        {
            const int x1 = std::clamp(int(std::floor(x)), 0, w - 1);
            const int y1 = std::clamp(int(std::floor(y)), 0, h - 1);
            const int x2 = std::min(x1 + 1, w - 1);
            const int y2 = std::min(y1 + 1, h - 1);
            const float tx = std::clamp(x - float(x1), 0.f, 1.f);
            const float ty = std::clamp(y - float(y1), 0.f, 1.f);

            const RGBColor &c00 = pixels[size_t(y1) * w + x1];
            const RGBColor &c10 = pixels[size_t(y1) * w + x2];
            const RGBColor &c01 = pixels[size_t(y2) * w + x1];
            const RGBColor &c11 = pixels[size_t(y2) * w + x2];

            return c00 * ((1.f - tx) * (1.f - ty)) +
                   c10 * (tx * (1.f - ty)) +
                   c01 * ((1.f - tx) * ty) + c11 * (tx * ty);
        }
    } // namespace

    void AberrationEffect::ApplyRGB(std::vector<RGBColor> &rgb,
                                    const FilmEffectContext &ctx)
    {
        if (!Active())
            return;

        const int w = ctx.xCount, h = ctx.yCount;
        const float invXRes = 1.f / float(ctx.xRes);
        const float invYRes = 1.f / float(ctx.yRes);
        const float amount = m_amount;

        // Every output pixel reads arbitrary source pixels.
        const std::vector<RGBColor> src = rgb;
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

                                      // Legacy resamples R/B radially
                                      // outward and G inward.
                                      const float rbx =
                                          (0.5f + nx * (1.f + t * amount)) *
                                              float(ctx.xRes) -
                                          float(ctx.xStart);
                                      const float rby =
                                          (0.5f + ny * (1.f + t * amount)) *
                                              float(ctx.yRes) -
                                          float(ctx.yStart);
                                      const float gx =
                                          (0.5f + nx * (1.f - t * amount)) *
                                              float(ctx.xRes) -
                                          float(ctx.xStart);
                                      const float gy =
                                          (0.5f + ny * (1.f - t * amount)) *
                                              float(ctx.yRes) -
                                          float(ctx.yStart);

                                      const RGBColor rb = BilinearSampleRGB(
                                          src, w, h, rbx, rby);
                                      const RGBColor g = BilinearSampleRGB(
                                          src, w, h, gx, gy);

                                      const size_t i = size_t(y) * w + x;
                                      out[i] =
                                          RGBColor(rb[0], g[1], rb[2]);
                                  }
                              }
                          });
    }

    void AberrationEffect::SetParameterValue(luxComponentParameters param,
                                             double value)
    {
        switch (param)
        {
        case LUX_FILM_ABERRATION_ENABLED:
            m_enabled = value != 0.f;
            break;
        case LUX_FILM_ABERRATION_AMOUNT:
            m_amount = float(value);
            break;
        default:
            break;
        }
    }

    bool AberrationEffect::TryGetParameterValue(luxComponentParameters param,
                                                double &out) const
    {
        switch (param)
        {
        case LUX_FILM_ABERRATION_ENABLED:
            out = m_enabled ? 1.0 : 0.0;
            return true;
        case LUX_FILM_ABERRATION_AMOUNT:
            out = m_amount;
            return true;
        default:
            return false;
        }
    }

    std::unique_ptr<FilmEffect>
    AberrationEffect::CreateFilmEffect(const ParamSet &ps)
    {
        // Legacy misspelling kept for .lxs compatibility.
        return std::make_unique<AberrationEffect>(
            ps.FindOneBool("abberation_enabled", false),
            ps.FindOneFloat("abberation_amount", 0.005f));
    }

    LUX2_REGISTER_FILM_EFFECT(AberrationEffect, "aberration");

} // namespace lux2
