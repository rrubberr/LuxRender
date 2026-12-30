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

#ifndef LUX2_GAUSSIAN_H
#define LUX2_GAUSSIAN_H

#include "core/filter.h"

#include <cmath>
#include <memory>

namespace lux2
{

struct PluginContext;

class GaussianFilter : public Filter
{
  public:
    GaussianFilter(float xw, float yw, float alpha)
        : xWidth_(xw), yWidth_(yw), alpha_(alpha),
          expX_(std::exp(-alpha * xw * xw)), expY_(std::exp(-alpha * yw * yw))
    {
    }

    float
    GetXWidth() const override
    {
        return xWidth_;
    }
    float
    GetYWidth() const override
    {
        return yWidth_;
    }

    // Separable 1D kernels.
    float
    EvaluateX(float dx) const override
    {
        return G(dx, expX_);
    }
    float
    EvaluateY(float dy) const override
    {
        return G(dy, expY_);
    }

    // Ealuate the windowed Gaussian directly on the lanes.
    FloatP
    EvaluateXP(const FloatP &dx) const override
    {
        return enoki::max(enoki::exp(-alpha_ * dx * dx) - expX_, FloatP(0.f));
    }
    FloatP
    EvaluateYP(const FloatP &dy) const override
    {
        return enoki::max(enoki::exp(-alpha_ * dy * dy) - expY_, FloatP(0.f));
    }

    static std::shared_ptr<Filter> CreateFilter(const PluginContext &ctx);

  private:
    float
    G(float d, float expv) const
    {
        return std::max(0.f, std::exp(-alpha_ * d * d) - expv);
    }

    float xWidth_, yWidth_, alpha_, expX_, expY_;
};

} // namespace lux2

#endif // LUX2_GAUSSIAN_H
