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

#include "shapes/hyperboloid.h"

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

HyperboloidShape::HyperboloidShape(const Transform &toWorld, const Point3f &p1,
                                   const Point3f &p2, float phiMaxDeg,
                                   int phiSegments, int vSegments)
    : toWorld_(toWorld), p1_(p1), p2_(p2)
{
    if (p2_.z() == 0.f)
        std::swap(p1_, p2_);
    phiMax_ = enoki::deg_to_rad(enoki::clamp(phiMaxDeg, 0.f, 360.f));
    nu_ = phiSegments > 1 ? phiSegments : 2;
    nv_ = vSegments > 1 ? vSegments : 2;
}

BBox
HyperboloidShape::WorldBound() const
{
    const float r = std::max(std::sqrt(p1_.x() * p1_.x() + p1_.y() * p1_.y()),
                             std::sqrt(p2_.x() * p2_.x() + p2_.y() * p2_.y()));
    return TransformBound(toWorld_, Point3f(-r, -r, std::min(p1_.z(), p2_.z())),
                          Point3f(r, r, std::max(p1_.z(), p2_.z())));
}

void
HyperboloidShape::Tessellate(const Transform & /*worldToCamera*/,
                             std::vector<TriangleDesc> &out) const
{
    const float dx = p2_.x() - p1_.x(), dy = p2_.y() - p1_.y(),
                dz = p2_.z() - p1_.z();
    auto eval = [this, dx, dy, dz](float s, float t)
        {
            const float phi = s * phiMax_;
            const float c = std::cos(phi), sn = std::sin(phi);
            // Point on the segment, then rotate it by phi.
            const float x = GridLerp(p1_.x(), p2_.x(), t);
            const float y = GridLerp(p1_.y(), p2_.y(), t);
            GridVertex g;
            g.p = Point3f(x * c - y * sn, x * sn + y * c,
                          GridLerp(p1_.z(), p2_.z(), t));
            // The normal is undefined on the axis, so step just off it.
            float nx = x, ny = y;
            if (nx * nx + ny * ny < 1e-12f)
                {
                    const float e = t < 0.5f ? 1e-3f : -1e-3f;
                    nx += e * dx;
                    ny += e * dy;
                }
            // dP/dphi x dP/dt, taken at phi = 0 and then rotated.
            const float ax = nx * dz, ay = ny * dz, az = -(nx * dx + ny * dy);
            g.n = enoki::normalize(
                Normal3f(ax * c - ay * sn, ax * sn + ay * c, az));
            g.uv = UV(s, t);
            return g;
        };
    TessellateGrid(toWorld_, nu_, nv_, IsFullTurn(phiMax_), false, eval, out);
}

std::shared_ptr<Shape>
HyperboloidShape::CreateShape(const PluginContext &ctx)
{
    const ParamSet &p = ctx.Params();
    const Point3f p1 = p.FindOnePoint("p1", Point3f(0.f, 0.f, 0.f));
    const Point3f p2 = p.FindOnePoint("p2", Point3f(1.f, 1.f, 1.f));
    const float phimax = p.FindOneFloat("phimax", 360.f);
    const int nu = p.FindOneInt("phisegments", 64);
    const int nv = p.FindOneInt("vsegments", 32);
    return std::make_shared<HyperboloidShape>(ctx.transform, p1, p2, phimax, nu,
                                              nv);
}

LUX2_REGISTER_SHAPE(HyperboloidShape, "hyperboloid");

} // namespace lux2
