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

#include "cameras/orthographic.h"

#include "core/dynload.h"
#include "core/error.h"
#include "core/math/math.h"
#include "core/paramset.h"
#include "core/register.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace lux2
{
    OrthoCamera::OrthoCamera(const Transform &cameraToWorld,
                             const float screen[4], float hither, float yon,
                             float shutterOpen, int xRes, int yRes)
        : m_cameraToWorld(cameraToWorld),
          m_worldToCamera(cameraToWorld.inverse()),
          m_screenX0(screen[0]), m_screenX1(screen[1]),
          m_screenY0(screen[2]), m_screenY1(screen[3]),
          m_hither(hither), m_yon(yon), m_shutterOpen(shutterOpen),
          m_xRes(xRes), m_yRes(yRes)
    {
        (void)m_shutterOpen; // static transform

        // Constant forward view direction in world space.
        m_normal = normalize(m_cameraToWorld *
                             Vector3fP(FloatP(0.f), FloatP(0.f), FloatP(1.f)));

        // Physical film area per pixel.
        const float screenDx = screen[1] - screen[0];
        const float screenDy = screen[3] - screen[2];
        const float xPixelWidth = screenDx / float(xRes);
        const float yPixelHeight = screenDy / float(yRes);
        m_apixel = xPixelWidth * yPixelHeight;
        // Legacy posPdf == (xRes*yRes)/(screenDx*screenDy) == 1/apixel.
        m_posPdf = 1.f / m_apixel;
    }

    void OrthoCamera::GenerateRay(const FloatP &x, const FloatP &y,
                                  const FloatP &time, RayP *ray,
                                  FloatP *weight, MaskP active,
                                  const FloatP &, const FloatP &) const
    {
        // Raster -> film-plane screen coords (same mapping as perspective,
        // minus the tanHalf scale; y is flipped so raster row 0 == +Y).
        const FloatP fx = x / FloatP(float(m_xRes));
        const FloatP fy = y / FloatP(float(m_yRes));
        const FloatP screenX = m_screenX0 + (m_screenX1 - m_screenX0) * fx;
        const FloatP screenY = m_screenY1 + (m_screenY0 - m_screenY1) * fy;

        // Origin on the film plane at camera-space z == 0.
        const Point3fP originWorld =
            m_cameraToWorld * Point3fP(screenX, screenY, FloatP(0.f));

        enoki::masked(ray->o, active) = originWorld;
        enoki::masked(ray->d, active) = m_normal; // parallel rays
        // Axial unit ray path distance == axial distance, so clip.
        enoki::masked(ray->mint, active) = FloatP(m_hither);
        enoki::masked(ray->maxt, active) = FloatP(m_yon);
        enoki::masked(ray->time, active) = time;
        if (weight)
            enoki::masked(*weight, active) = FloatP(1.f);
    }

    void OrthoCamera::SampleRay(const FloatP &uPixelX, const FloatP &uPixelY,
                                const FloatP &time, RayP *ray, FloatP *pdf,
                                FloatP *weight, MaskP active,
                                const FloatP &uLensX,
                                const FloatP &uLensY) const
    {
        const FloatP x = uPixelX * FloatP(float(m_xRes));
        const FloatP y = uPixelY * FloatP(float(m_yRes));
        GenerateRay(x, y, time, ray, weight, active, uLensX, uLensY);
        enoki::masked(*pdf, active) = Pdf(*ray, active);
    }

    FloatP OrthoCamera::Pdf(const RayP &ray, MaskP active) const
    {
        // An ortho primary ray is a directional delta over the film plane.
        // Density is the area density 1/apixel.
        const Vector3fP d = normalize(ray.d);
        const FloatP cosT = dot(d, m_normal);
        MaskP valid = active && (cosT > FloatP(1.f - EPS_ONE));

        const Point3fP oCam = m_worldToCamera * ray.o;
        valid = valid && (oCam.x() >= FloatP(m_screenX0)) &&
                (oCam.x() <= FloatP(m_screenX1)) &&
                (oCam.y() >= FloatP(m_screenY0)) &&
                (oCam.y() <= FloatP(m_screenY1));

        return select(valid, FloatP(m_posPdf), FloatP(0.f));
    }

    MaskP OrthoCamera::Project(const Vector3fP &dirWorld, FloatP *x, FloatP *y,
                               FloatP *We, FloatP *cosCam, MaskP active,
                               const Point3fP &origin) const
    {
        // Film coordinates are the camera vertex's lateral position.
        const Vector3fP d = normalize(m_worldToCamera * dirWorld);
        const FloatP cosT = d.z();
        MaskP valid = active && (cosT > FloatP(1.f - EPS_ONE));

        const Point3fP oCam = m_worldToCamera * origin;
        const FloatP fx = (oCam.x() - FloatP(m_screenX0)) /
                          FloatP(m_screenX1 - m_screenX0);
        const FloatP fy = (oCam.y() - FloatP(m_screenY1)) /
                          FloatP(m_screenY0 - m_screenY1);
        enoki::masked(*x, active) = fx * FloatP(float(m_xRes));
        enoki::masked(*y, active) = fy * FloatP(float(m_yRes));
        enoki::masked(*cosCam, active) = cosT;
        enoki::masked(*We, active) = FloatP(m_posPdf);

        return valid && (*x >= FloatP(0.f)) && (*x < FloatP(float(m_xRes))) &&
               (*y >= FloatP(0.f)) && (*y < FloatP(float(m_yRes)));
    }

    std::shared_ptr<Camera> OrthoCamera::CreateCamera(const PluginContext &ctx)
    {
        int xRes = 800, yRes = 600;
        if (ctx.filmParams)
        {
            xRes = ctx.filmParams->FindOneInt("xresolution", 800);
            yRes = ctx.filmParams->FindOneInt("yresolution", 600);
        }

        const ParamSet &params = ctx.Params();

        // Common parameters.
        const float hither =
            std::max(1e-4f, params.FindOneFloat("hither", 1e-3f));
        const float yon =
            std::min(params.FindOneFloat("yon", 1e30f), 1e30f);
        const float shutterOpen = params.FindOneFloat("shutteropen", 0.f);

        // Accepted for lxs compatibility but inert.
        params.FindOneFloat("shutterclose", 1.f);
        const std::string shutterDistribution =
            params.FindOneString("shutterdistribution", "uniform");
        if (shutterDistribution != "uniform" && shutterDistribution != "gaussian")
        {
            LOG(LUX_WARNING, LUX_BADTOKEN)
                << "Distribution '" << shutterDistribution
                << "' for orthographic camera shutter sampling unknown. "
                << "Using \"uniform\".";
        }
        params.FindOneFloat("lensradius", 0.f);
        params.FindOneFloat("focaldistance", 1e30f);
        params.FindOneBool("autofocus", false);

        // Frame aspect ratio -> default screen window.
        const float frame = params.FindOneFloat(
            "frameaspectratio", float(xRes) / float(yRes));
        float screen[4];
        if (frame > 1.f)
        {
            screen[0] = -frame;
            screen[1] = frame;
            screen[2] = -1.f;
            screen[3] = 1.f;
        }
        else
        {
            screen[0] = -1.f;
            screen[1] = 1.f;
            screen[2] = -1.f / frame;
            screen[3] = 1.f / frame;
        }
        std::uint32_t swi = 0;
        const float *sw = params.FindFloat("screenwindow", &swi);
        if (sw && swi == 4)
            for (int i = 0; i < 4; ++i)
                screen[i] = sw[i];

        return std::make_shared<OrthoCamera>(ctx.transform, screen, hither, yon,
                                             shutterOpen, xRes, yRes);
    }

    LUX2_REGISTER_CAMERA(OrthoCamera, "orthographic");

} // namespace lux2
