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

#include "shapes/sphere.h"

#include "core/dynload.h"
#include "core/math/math.h"
#include "core/paramset.h"
#include "core/register.h"
#include "shapes/paramgrid.h"

#include <enoki/array.h>

#include <cmath>

namespace lux2
{

SphereShape::SphereShape(const Transform &toWorld, float radius, float zMin,
                         float zMax, float phiMaxDeg, int phiSegments,
                         int thetaSegments)
    : toWorld_(toWorld), radius_(radius)
{
    zMin_ = enoki::clamp(zMin < zMax ? zMin : zMax, -radius, radius);
    zMax_ = enoki::clamp(zMin < zMax ? zMax : zMin, -radius, radius);
    thetaMin_ = std::acos(enoki::clamp(zMin_ / radius, -1.f, 1.f));
    thetaMax_ = std::acos(enoki::clamp(zMax_ / radius, -1.f, 1.f));
    phiMax_ = enoki::deg_to_rad(enoki::clamp(phiMaxDeg, 0.f, 360.f));
    nu_ = phiSegments > 1 ? phiSegments : 2;
    nv_ = thetaSegments > 1 ? thetaSegments : 2;
}

BBox
SphereShape::WorldBound() const
{
    return TransformBound(toWorld_, Point3f(-radius_, -radius_, zMin_),
                          Point3f(radius_, radius_, zMax_));
}

void
SphereShape::Tessellate(const Transform & /*worldToCamera*/,
                        std::vector<TriangleDesc> &out) const
{
    auto eval = [this](float s, float t)
        {
            const float phi = s * phiMax_;
            const float theta = GridLerp(thetaMin_, thetaMax_, t);
            float sinT = std::sin(theta);
            if (std::abs(sinT) < 1e-6f)
                sinT = 0.f; // close the pole exactly
            const float cosT = std::cos(theta);
            const float c = std::cos(phi), sn = std::sin(phi);
            GridVertex g;
            g.p = Point3f(radius_ * sinT * c, radius_ * sinT * sn,
                          radius_ * cosT);
            g.n = enoki::normalize(Normal3f(g.p.x(), g.p.y(), g.p.z()));
            g.uv = UV(s, t);
            return g;
        };
    TessellateGrid(toWorld_, nu_, nv_, IsFullTurn(phiMax_), false, eval, out);
}

std::shared_ptr<Shape>
SphereShape::CreateShape(const PluginContext &ctx)
{
    const ParamSet &p = ctx.Params();
    const float radius = p.FindOneFloat("radius", 1.f);
    const float zmin = p.FindOneFloat("zmin", -radius);
    const float zmax = p.FindOneFloat("zmax", radius);
    const float phimax = p.FindOneFloat("phimax", 360.f);
    const int nu = p.FindOneInt("phisegments", 64);
    const int nv = p.FindOneInt("thetasegments", 32);
    return std::make_shared<SphereShape>(ctx.transform, radius, zmin, zmax,
                                         phimax, nu, nv);
}

LUX2_REGISTER_SHAPE(SphereShape, "sphere");

} // namespace lux2
