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

#ifndef LUX2_SHAPE_LENSCOMPONENT_H
#define LUX2_SHAPE_LENSCOMPONENT_H

#include "core/shape.h"
#include "core/math/bbox.h"
#include "core/math/transform.h"

#include <memory>

namespace lux2
{

class PluginContext;

// Spherical lens surface; the part of a sphere inside the aperture cylinder.
class LensComponentShape : public Shape
{
  public:
    LensComponentShape(const Transform &toWorld, float radius, float zMin,
                       float zMax, float phiMaxDeg, float aperture,
                       int phiSegments, int thetaSegments);

    void Tessellate(const Transform &worldToCamera,
                    std::vector<TriangleDesc> &out) const override;
    BBox WorldBound() const override;

    static std::shared_ptr<Shape> CreateShape(const PluginContext &ctx);

  private:
    Transform toWorld_;
    float radius_;
    float apRadius_; // aperture is a diameter
    float zMin_, zMax_;
    float thetaMin_, thetaMax_; // radians, named as in SphereShape
    float phiMax_;              // radians
    int nu_, nv_;               // grid resolution (phi, theta) per cap
};

} // namespace lux2

#endif // LUX2_SHAPE_LENSCOMPONENT_H
