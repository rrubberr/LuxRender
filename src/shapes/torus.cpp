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

#include "shapes/torus.h"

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

TorusShape::TorusShape(const Transform &toWorld, float majorRadius,
                       float minorRadius, float thetaMinDeg, float thetaMaxDeg,
                       float phiMaxDeg, int phiSegments, int thetaSegments)
    : toWorld_(toWorld), majorRadius_(majorRadius), minorRadius_(minorRadius)
{
    thetaMin_ = enoki::deg_to_rad(
        enoki::clamp(std::min(thetaMinDeg, thetaMaxDeg), 0.f, 360.f));
    thetaMax_ = enoki::deg_to_rad(
        enoki::clamp(std::max(thetaMinDeg, thetaMaxDeg), 0.f, 360.f));
    phiMax_ = enoki::deg_to_rad(enoki::clamp(phiMaxDeg, 0.f, 360.f));
    nu_ = phiSegments > 1 ? phiSegments : 2;
    nv_ = thetaSegments > 1 ? thetaSegments : 2;
}

BBox
TorusShape::WorldBound() const
{
    const float r = majorRadius_ + minorRadius_;
    return TransformBound(toWorld_, Point3f(-r, -r, -minorRadius_),
                          Point3f(r, r, minorRadius_));
}

void
TorusShape::Tessellate(const Transform & /*worldToCamera*/,
                       std::vector<TriangleDesc> &out) const
{
    auto eval = [this](float s, float t)
        {
            const float phi = s * phiMax_;
            const float theta = GridLerp(thetaMin_, thetaMax_, t);
            const float c = std::cos(phi), sn = std::sin(phi);
            const float cosT = std::cos(theta), sinT = std::sin(theta);
            const float ring = majorRadius_ + minorRadius_ * cosT;
            GridVertex g;
            g.p = Point3f(ring * c, ring * sn, minorRadius_ * sinT);
            g.n = Normal3f(cosT * c, cosT * sn, sinT);
            g.uv = UV(s, t);
            return g;
        };
    TessellateGrid(toWorld_, nu_, nv_, IsFullTurn(phiMax_),
                   IsFullTurn(thetaMax_ - thetaMin_), eval, out);
}

std::shared_ptr<Shape>
TorusShape::CreateShape(const PluginContext &ctx)
{
    const ParamSet &p = ctx.Params();
    const float major = p.FindOneFloat("majorradius", 1.f);
    const float minor = p.FindOneFloat("minorradius", 0.25f);
    const float thetamin = p.FindOneFloat("thetamin", 0.f);
    const float thetamax = p.FindOneFloat("thetamax", 360.f);
    const float phimax = p.FindOneFloat("phimax", 360.f);
    const int nu = p.FindOneInt("phisegments", 64);
    const int nv = p.FindOneInt("thetasegments", 32);
    return std::make_shared<TorusShape>(ctx.transform, major, minor, thetamin,
                                        thetamax, phimax, nu, nv);
}

LUX2_REGISTER_SHAPE(TorusShape, "torus");

} // namespace lux2
