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

#include "shapes/paraboloid.h"

#include "core/dynload.h"
#include "core/math/math.h"
#include "core/paramset.h"
#include "core/register.h"
#include "shapes/paramgrid.h"

#include <enoki/array.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace lux2
{

ParaboloidShape::ParaboloidShape(const Transform &toWorld, float radius,
                                 float zMin, float zMax, float phiMaxDeg,
                                 int phiSegments, int zSegments)
    : toWorld_(toWorld), radius_(radius), zMin_(std::min(zMin, zMax)),
      zMax_(std::max(zMin, zMax))
{
    phiMax_ = enoki::deg_to_rad(enoki::clamp(phiMaxDeg, 0.f, 360.f));
    nu_ = phiSegments > 1 ? phiSegments : 2;
    nv_ = zSegments > 1 ? zSegments : 2;
}

BBox
ParaboloidShape::WorldBound() const
{
    // With zmax < 0 the surface is widest at zmin, beyond radius.
    const float r = zMax_ < 0.f ? radius_ * std::sqrt(zMin_ / zMax_) : radius_;
    return TransformBound(toWorld_, Point3f(-r, -r, zMin_),
                          Point3f(r, r, zMax_));
}

void
ParaboloidShape::Tessellate(const Transform & /*worldToCamera*/,
                            std::vector<TriangleDesc> &out) const
{
    if (zMax_ == 0.f || zMin_ == zMax_)
        return;
    // k = r / radius at zmin.
    const float k0 = std::sqrt(std::max(0.f, zMin_ / zMax_));
    const float sign = zMax_ > 0.f ? 1.f : -1.f;
    auto eval = [this, k0, sign](float s, float t)
        {
            const float phi = s * phiMax_;
            const float c = std::cos(phi), sn = std::sin(phi);
            const float k = GridLerp(k0, 1.f, t);
            const float z = zMax_ * k * k;
            const float slope = 2.f * std::abs(zMax_) * k;
            GridVertex g;
            g.p = Point3f(radius_ * k * c, radius_ * k * sn, z);
            g.n = enoki::normalize(
                Normal3f(slope * c, slope * sn, -sign * radius_));
            g.uv = UV(s, (z - zMin_) / (zMax_ - zMin_));
            return g;
        };
    TessellateGrid(toWorld_, nu_, nv_, IsFullTurn(phiMax_), false, eval, out);
}

std::shared_ptr<Shape>
ParaboloidShape::CreateShape(const PluginContext &ctx)
{
    const ParamSet &p = ctx.Params();
    const float radius = p.FindOneFloat("radius", 1.f);
    const float zmin = p.FindOneFloat("zmin", 0.f);
    const float zmax = p.FindOneFloat("zmax", 1.f);
    const float phimax = p.FindOneFloat("phimax", 360.f);
    const int nu = p.FindOneInt("phisegments", 64);
    const int nv = p.FindOneInt("zsegments", 32);
    return std::make_shared<ParaboloidShape>(ctx.transform, radius, zmin, zmax,
                                             phimax, nu, nv);
}

LUX2_REGISTER_SHAPE(ParaboloidShape, "paraboloid");

} // namespace lux2
