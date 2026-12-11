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

#ifndef LUX2_ENVIRONMENT_H
#define LUX2_ENVIRONMENT_H

#include "core/camera.h"
#include "core/math/transform.h"

#include <memory>

namespace lux2
{

    struct PluginContext;

    // Environment (panoramic) camera.
    class EnvironmentCamera : public Camera
    {
    public:
        EnvironmentCamera(const Transform &cameraToWorld, float hither,
                          float yon, float shutterOpen, int xRes, int yRes);

        void GenerateRay(const FloatP &x, const FloatP &y, const FloatP &time,
                         RayP *ray, FloatP *weight,
                         MaskP active = MaskP(true),
                         const FloatP &uLensX = FloatP(0.f),
                         const FloatP &uLensY = FloatP(0.f)) const override;

        void SampleRay(const FloatP &uPixelX, const FloatP &uPixelY,
                       const FloatP &time, RayP *ray, FloatP *pdf,
                       FloatP *weight, MaskP active = MaskP(true),
                       const FloatP &uLensX = FloatP(0.f),
                       const FloatP &uLensY = FloatP(0.f)) const override;

        // Solid angle density 1 / (2*pi^2*sin(theta)) of the ray direction.
        FloatP Pdf(const RayP &ray, MaskP active = MaskP(true)) const override;

        MaskP Project(const Vector3fP &dirWorld, FloatP *x, FloatP *y,
                      FloatP *We, FloatP *cosCam,
                      MaskP active, const Point3fP &origin) const override;

        // No lens so pixel jitter only.
        int SampleDimensionCount() const override { return 0; }

        int PixelWidth() const override { return m_xRes; }
        int PixelHeight() const override { return m_yRes; }

        bool OriginPoint(Point3f *out) const override;

        // Directional delta per pixel with zero beam width, angular footprint of
        // one pixel.
        void PrimaryCone(FloatP *width, FloatP *spread) const override
        {
            *width = FloatP(0.f);
            *spread = FloatP(m_pixelSpread);
        }

        static std::shared_ptr<Camera> CreateCamera(const PluginContext &ctx);

    private:
        Transform m_cameraToWorld;
        Transform m_worldToCamera;  // inverse
        Point3fP m_pos;             // single ray origin (world)
        float m_hither, m_yon;
        float m_shutterOpen;
        int m_xRes, m_yRes;
        float m_pixelSpread;        // angular size of one pixel (radians)
    };

} // namespace lux2

#endif // LUX2_ENVIRONMENT_H
