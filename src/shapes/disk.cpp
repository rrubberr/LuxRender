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

#include "shapes/disk.h"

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

DiskShape::DiskShape(const Transform &toWorld, float height, float radius,
                     float innerRadius, float phiMaxDeg, int phiSegments,
                     int radialSegments)
    : toWorld_(toWorld), height_(height), radius_(radius),
      innerRadius_(innerRadius > 0.f ? innerRadius : 0.f)
{
    phiMax_ = enoki::deg_to_rad(enoki::clamp(phiMaxDeg, 0.f, 360.f));
    nu_ = phiSegments > 1 ? phiSegments : 2;
    nv_ = radialSegments > 1 ? radialSegments : 2;
}

BBox
DiskShape::WorldBound() const
{
    return TransformBound(toWorld_, Point3f(-radius_, -radius_, height_),
                          Point3f(radius_, radius_, height_));
}

void
DiskShape::Tessellate(const Transform & /*worldToCamera*/,
                      std::vector<TriangleDesc> &out) const
{
    if (innerRadius_ >= radius_)
        return;
    auto eval = [this](float s, float t)
        {
            const float phi = s * phiMax_;
            // t runs from the outer rim inwards.
            const float r = GridLerp(radius_, innerRadius_, t);
            GridVertex g;
            g.p = Point3f(r * std::cos(phi), r * std::sin(phi), height_);
            g.n = Normal3f(0.f, 0.f, 1.f);
            g.uv = UV(s, t);
            return g;
        };
    TessellateGrid(toWorld_, nu_, nv_, IsFullTurn(phiMax_), false, eval, out);
}

std::shared_ptr<Shape>
DiskShape::CreateShape(const PluginContext &ctx)
{
    const ParamSet &p = ctx.Params();
    const float height = p.FindOneFloat("height", 0.f);
    const float radius = p.FindOneFloat("radius", 1.f);
    const float inner = p.FindOneFloat("innerradius", 0.f);
    const float phimax = p.FindOneFloat("phimax", 360.f);
    const int nu = p.FindOneInt("phisegments", 64);
    const int nv = p.FindOneInt("radialsegments", 2);
    return std::make_shared<DiskShape>(ctx.transform, height, radius, inner,
                                       phimax, nu, nv);
}

LUX2_REGISTER_SHAPE(DiskShape, "disk");

} // namespace lux2
