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

#include "film/bloom.h"

#include "core/paramset.h"

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

#include <algorithm>
#include <cmath>

namespace lux2
{
    namespace
    {
        // First zero of J_1, used to scale the airy profile.
        constexpr float kAiryZero = 3.8317f;
        // Best fit sigma^2 of the gaussian approximation to the airy
        // function (RMSE fit, same constant as legacy).
        constexpr float kAirySigma2 = 1.698022698724f;

        // Build the radial bloom lookup table indexed by squared distance.
        std::vector<float> BuildBloomTable(int bloomWidth)
        {
            std::vector<float> table(2 * bloomWidth * bloomWidth + 1, 0.f);
            for (int i = 0; i < bloomWidth * bloomWidth; ++i)
            {
                const float dist = kAiryZero * std::sqrt(float(i)) /
                                   float(bloomWidth);
                if (dist == 0.f)
                    table[i] = 1.f;
                else if (dist >= kAiryZero)
                    table[i] = 0.f;
                else
                    table[i] = std::exp(-dist * dist / kAirySigma2);
            }
            return table;
        }
    } // namespace

    void BloomEffect::ApplyXYZ(std::vector<XYZColor> &xyz,
                               const FilmEffectContext &ctx)
    {
        if (!Active())
            return;

        const int w = ctx.xCount, h = ctx.yCount;
        // A deleted layer stays gone until an explicit update.
        if (!m_haveLayer && !m_dirty)
            return;
        if (m_dirty || m_layerW != w || m_layerH != h)
        {
            RebuildLayer(xyz, ctx);
            m_dirty = false;
            m_haveLayer = true;
        }

        // Mix the cached layer in.
        const float bw = m_weight;
        XYZColor *dst = xyz.data();
        const XYZColor *src = m_layer.data();
        const size_t n = m_layer.size();
        tbb::parallel_for(tbb::blocked_range<size_t>(0, n),
                          [&](const tbb::blocked_range<size_t> &r)
                          {
                              for (size_t i = r.begin(); i < r.end(); ++i)
                                  dst[i] = enoki::lerp(dst[i], src[i], bw);
                          });
    }

    void BloomEffect::RebuildLayer(const std::vector<XYZColor> &src,
                                   const FilmEffectContext &ctx)
    {
        const int w = ctx.xCount, h = ctx.yCount;

        // Image space extent of the effect, scaled by the full frame.
        const int bloomSupport =
            int(m_radius * float(std::max(ctx.xRes, ctx.yRes)));
        const int bloomWidth = bloomSupport / 2;
        if (bloomWidth < 1)
        {
            // Radius too small to blur so the layer equals the image.
            m_layer = src;
            m_layerW = w;
            m_layerH = h;
            return;
        }

        const std::vector<float> table = BuildBloomTable(bloomWidth);

        m_layer.assign(size_t(w) * size_t(h), XYZColor(0.f));
        m_layerW = w;
        m_layerH = h;

        // Horizontal pass src -> layer.
        tbb::parallel_for(tbb::blocked_range<int>(0, h),
                          [&](const tbb::blocked_range<int> &rows)
                          {
                              for (int y = rows.begin(); y < rows.end(); ++y)
                              {
                                  const XYZColor *srow =
                                      src.data() + size_t(y) * w;
                                  XYZColor *lrow =
                                      m_layer.data() + size_t(y) * w;
                                  for (int x = 0; x < w; ++x)
                                  {
                                      const int x0 =
                                          std::max(x, bloomWidth) - bloomWidth;
                                      const int x1 =
                                          std::min(x + bloomWidth, w - 1);
                                      float sumWt = 0.f;
                                      XYZColor acc(0.f);
                                      for (int bx = x0; bx <= x1; ++bx)
                                      {
                                          const int d = x - bx;
                                          const float wt =
                                              table[size_t(d * d)];
                                          if (wt == 0.f)
                                              continue;
                                          sumWt += wt;
                                          acc += srow[bx] * wt;
                                      }
                                      lrow[x] = acc / sumWt;
                                  }
                              }
                          });

        // Vertical pass layer -> layer through a scratch.
        tbb::parallel_for(tbb::blocked_range<int>(0, w),
                          [&](const tbb::blocked_range<int> &cols)
                          {
                              std::vector<XYZColor> col(size_t(h),
                                                        XYZColor(0.f));
                              for (int x = cols.begin(); x < cols.end(); ++x)
                              {
                                  for (int y = 0; y < h; ++y)
                                  {
                                      const int y0 =
                                          std::max(y, bloomWidth) - bloomWidth;
                                      const int y1 =
                                          std::min(y + bloomWidth, h - 1);
                                      float sumWt = 0.f;
                                      XYZColor acc(0.f);
                                      for (int by = y0; by <= y1; ++by)
                                      {
                                          const int d = y - by;
                                          const float wt =
                                              table[size_t(d * d)];
                                          if (wt == 0.f)
                                              continue;
                                          sumWt += wt;
                                          acc += m_layer[size_t(by) * w + x] *
                                                 wt;
                                      }
                                      col[y] = acc / sumWt;
                                  }
                                  for (int y = 0; y < h; ++y)
                                      m_layer[size_t(y) * w + x] = col[y];
                              }
                          });
    }

    void BloomEffect::SetParameterValue(luxComponentParameters param,
                                        double value)
    {
        switch (param)
        {
        case LUX_FILM_BLOOMRADIUS:
            if (m_radius != float(value))
            {
                m_radius = float(value);
                m_dirty = true;
            }
            break;
        case LUX_FILM_BLOOMWEIGHT:
            // Weight only affects the mix, not the layer itself.
            m_weight = float(value);
            break;
        case LUX_FILM_UPDATEBLOOMLAYER:
            if (value != 0.f)
                m_dirty = true;
            break;
        case LUX_FILM_DELETEBLOOMLAYER:
            if (value != 0.f)
            {
                // Drop the layer and do not set dirty
                m_layer.clear();
                m_layerW = m_layerH = 0;
                m_haveLayer = false;
                m_dirty = false;
            }
            break;
        default:
            break;
        }
    }

    bool BloomEffect::TryGetParameterValue(luxComponentParameters param,
                                           double &out) const
    {
        switch (param)
        {
        case LUX_FILM_BLOOMRADIUS:
            out = m_radius;
            return true;
        case LUX_FILM_BLOOMWEIGHT:
            out = m_weight;
            return true;
        default:
            return false;
        }
    }

    std::unique_ptr<FilmEffect> BloomEffect::CreateFilmEffect(const ParamSet &ps)
    {
        // Instantiated even when disabled so runtime enable works.
        return std::make_unique<BloomEffect>(
            ps.FindOneBool("bloom_enabled", false),
            ps.FindOneFloat("bloom_radius", 0.07f),
            ps.FindOneFloat("bloom_weight", 0.25f));
    }

    LUX2_REGISTER_FILM_EFFECT(BloomEffect, "bloom");

} // namespace lux2
