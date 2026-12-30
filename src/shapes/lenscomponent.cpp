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

#include "shapes/lenscomponent.h"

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

LensComponentShape::LensComponentShape(const Transform &toWorld, float radius,
                                       float zMin, float zMax, float phiMaxDeg,
                                       float aperture, int phiSegments,
                                       int thetaSegments)
    : toWorld_(toWorld), radius_(radius), apRadius_(0.5f * aperture)
{
    zMin_ = enoki::clamp(std::min(zMin, zMax), -radius, radius);
    zMax_ = enoki::clamp(std::max(zMin, zMax), -radius, radius);
    thetaMin_ = std::acos(enoki::clamp(zMin_ / radius, -1.f, 1.f));
    thetaMax_ = std::acos(enoki::clamp(zMax_ / radius, -1.f, 1.f));
    phiMax_ = enoki::deg_to_rad(enoki::clamp(phiMaxDeg, 0.f, 360.f));
    nu_ = phiSegments > 1 ? phiSegments : 2;
    nv_ = thetaSegments > 1 ? thetaSegments : 2;
}

BBox
LensComponentShape::WorldBound() const
{
    const float r = std::min(apRadius_, radius_);
    return TransformBound(toWorld_, Point3f(-r, -r, zMin_),
                          Point3f(r, r, zMax_));
}

void
LensComponentShape::Tessellate(const Transform & /*worldToCamera*/,
                               std::vector<TriangleDesc> &out) const
{
    // One band of the sphere, theta0 (lower z) to theta1 (higher z).
    auto band = [this, &out](float theta0, float theta1)
        {
            if (theta0 <= theta1)
                return;
            auto eval = [this, theta0, theta1](float s, float t)
                {
                    const float phi = s * phiMax_;
                    const float theta = GridLerp(theta0, theta1, t);
                    float sinT = std::sin(theta);
                    if (std::abs(sinT) < 1e-6f)
                        sinT = 0.f; // close the pole exactly
                    const float cosT = std::cos(theta);
                    const Normal3f n(sinT * std::cos(phi), sinT * std::sin(phi),
                                     cosT);
                    GridVertex g;
                    g.p = Point3f(radius_ * n.x(), radius_ * n.y(),
                                  radius_ * n.z());
                    g.n = n;
                    g.uv = UV(s, (theta - thetaMin_) / (thetaMax_ - thetaMin_));
                    return g;
                };
            TessellateGrid(toWorld_, nu_, nv_, IsFullTurn(phiMax_), false, eval,
                           out);
        };

    if (apRadius_ >= radius_)
        {
            band(thetaMin_, thetaMax_);
            return;
        }
    // The aperture cuts a cap around each pole. zmin / zmax select them.
    const float pi = enoki::deg_to_rad(180.f);
    const float alpha = std::asin(apRadius_ / radius_);
    band(std::min(thetaMin_, pi), std::max(thetaMax_, pi - alpha));
    band(std::min(thetaMin_, alpha), std::max(thetaMax_, 0.f));
}

std::shared_ptr<Shape>
LensComponentShape::CreateShape(const PluginContext &ctx)
{
    const ParamSet &p = ctx.Params();
    const float radius = p.FindOneFloat("radius", 1.f);
    const float zmin = p.FindOneFloat("zmin", -radius);
    const float zmax = p.FindOneFloat("zmax", radius);
    const float phimax = p.FindOneFloat("phimax", 360.f);
    const float aperture = p.FindOneFloat("aperture", 1.f);
    const int nu = p.FindOneInt("phisegments", 64);
    const int nv = p.FindOneInt("thetasegments", 32);
    return std::make_shared<LensComponentShape>(ctx.transform, radius, zmin,
                                                zmax, phimax, aperture, nu, nv);
}

LUX2_REGISTER_SHAPE(LensComponentShape, "lenscomponent");

} // namespace lux2
