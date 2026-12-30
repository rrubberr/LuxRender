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

#ifndef LUX2_SPD_TABLE_H
#define LUX2_SPD_TABLE_H

#include "core/math/vecp.h"

#include <vector>

namespace lux2
{

// A regularly sampled spectral power distribution with lerp.
class RegularSPDTable
{
  public:
    RegularSPDTable() = default;

    // Build from n samples spanning [lMin, lMax].
    RegularSPDTable(float lMin, float lMax, const float *s, std::size_t n)
        : min_(lMin), max_(lMax), samples_(s, s + n)
    {
        const float delta = (max_ - min_) / float(samples_.size() - 1);
        invDelta_ = 1.f / delta;
    }

    // Single wavelength scalar sample (legacy SPD::Sample).
    float
    Sample(float lambda) const
    {
        const std::size_t n = samples_.size();
        if (n <= 1 || lambda < min_ || lambda > max_)
            return 0.f;
        const float x = (lambda - min_) * invDelta_;
        const std::size_t b0 = static_cast<std::size_t>(x);
        const std::size_t b1 = (b0 + 1 < n) ? b0 + 1 : n - 1;
        const float dx = x - float(b0);
        return samples_[b0] + dx * (samples_[b1] - samples_[b0]);
    }

    // Packet sample at one wavelength per lane.
    FloatP SampleP(const FloatP &lambda) const;

    // CIE luminance Y of the SPD, integrating against CIE_Y over the
    // matching function table and scaling by 683 (legacy SPD::Y).
    float Luminance() const;

    std::size_t
    Size() const
    {
        return samples_.size();
    }
    float
    Min() const
    {
        return min_;
    }
    float
    Max() const
    {
        return max_;
    }
    const std::vector<float> &
    Samples() const
    {
        return samples_;
    }

  private:
    float min_ = 0.f;
    float max_ = 0.f;
    float invDelta_ = 0.f;
    std::vector<float> samples_;
};

} // namespace lux2

#endif // LUX2_SPD_TABLE_H
