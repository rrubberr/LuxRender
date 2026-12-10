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

#ifndef LUX2_ORTHOGRAPHIC_H
#define LUX2_ORTHOGRAPHIC_H

#include "core/camera.h"
#include "core/math/transform.h"

#include <memory>

namespace lux2
{

    struct PluginContext;

    // Orthographic camera
    class OrthoCamera : public Camera
    {
    public:
        // screen[4] = {x0, x1, y0, y1} film plane window in world units.
        OrthoCamera(const Transform &cameraToWorld, const float screen[4],
                    float hither, float yon, float shutterOpen,
                    int xRes, int yRes);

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

        // Area density (1/apixel) of the film plane origin for an axial ray.
        FloatP Pdf(const RayP &ray, MaskP active = MaskP(true)) const override;

        MaskP Project(const Vector3fP &dirWorld, FloatP *x, FloatP *y,
                      FloatP *We, FloatP *cosCam,
                      MaskP active, const Point3fP &origin) const override;

        // No lens.
        int SampleDimensionCount() const override { return 0; }

        int PixelWidth() const override { return m_xRes; }
        int PixelHeight() const override { return m_yRes; }

        // Parallel beam of pixel sized cross section, zero angular spread.
        void PrimaryCone(FloatP *width, FloatP *spread) const override
        {
            *width = FloatP(std::sqrt(m_apixel));
            *spread = FloatP(0.f);
        }

        static std::shared_ptr<Camera> CreateCamera(const PluginContext &ctx);

    private:
        Transform m_cameraToWorld;
        Transform m_worldToCamera; // inverse
        Vector3fP m_normal;        // constant forward view direction
        float m_screenX0, m_screenX1, m_screenY0, m_screenY1;
        float m_apixel; // physical film area per pixel
        float m_posPdf; // 1 / apixel
        float m_hither, m_yon;
        float m_shutterOpen;
        int m_xRes, m_yRes;
    };

} // namespace lux2

#endif // LUX2_ORTHOGRAPHIC_H
