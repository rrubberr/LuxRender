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

#include "cameras/environment.h"

#include "core/dynload.h"
#include "core/error.h"
#include "core/math/geometry.h"
#include "core/math/math.h"
#include "core/paramset.h"
#include "core/register.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace lux2
{
    EnvironmentCamera::EnvironmentCamera(const Transform &cameraToWorld,
                                         float hither, float yon,
                                         float shutterOpen, int xRes, int yRes)
        : m_cameraToWorld(cameraToWorld),
          m_worldToCamera(cameraToWorld.inverse()),
          m_hither(hither), m_yon(yon), m_shutterOpen(shutterOpen),
          m_xRes(xRes), m_yRes(yRes)
    {
        (void)m_shutterOpen; // static transform

        // Single ray origin at the camera position.
        m_pos = m_cameraToWorld * Point3fP(FloatP(0.f), FloatP(0.f), FloatP(0.f));

        // Conservative angular footprint of one pixel (worst case sin=1).
        m_pixelSpread =
            std::max(PI / float(yRes), 2.f * PI / float(xRes));
    }

    void EnvironmentCamera::GenerateRay(const FloatP &x, const FloatP &y,
                                        const FloatP &time, RayP *ray,
                                        FloatP *weight, MaskP active,
                                        const FloatP &, const FloatP &) const
    {
        // Pixel -> spherical angles (legacy theta=pi*u2/yRes, phi=2pi*u1/xRes).
        const FloatP theta = PI * y / FloatP(float(m_yRes));
        const FloatP phi = FloatP(2.f) * PI * x / FloatP(float(m_xRes));

        const FloatP sinT = sin(theta);
        // Camera space direction (legacy ns) (-sinT*sinP, cosT, -sinT*cosP).
        const Vector3fP dirCam(-sinT * sin(phi), cos(theta),
                               -sinT * cos(phi));
        const Vector3fP dirWorld = normalize(m_cameraToWorld * dirCam);

        enoki::masked(ray->o, active) = m_pos;
        enoki::masked(ray->d, active) = dirWorld;
        enoki::masked(ray->mint, active) = FloatP(m_hither);
        enoki::masked(ray->maxt, active) = FloatP(m_yon);
        enoki::masked(ray->time, active) = time;
        if (weight)
            enoki::masked(*weight, active) = FloatP(1.f);
    }

    void EnvironmentCamera::SampleRay(const FloatP &uPixelX,
                                      const FloatP &uPixelY,
                                      const FloatP &time, RayP *ray,
                                      FloatP *pdf, FloatP *weight,
                                      MaskP active, const FloatP &uLensX,
                                      const FloatP &uLensY) const
    {
        const FloatP x = uPixelX * FloatP(float(m_xRes));
        const FloatP y = uPixelY * FloatP(float(m_yRes));
        GenerateRay(x, y, time, ray, weight, active, uLensX, uLensY);
        enoki::masked(*pdf, active) = Pdf(*ray, active);
    }

    FloatP EnvironmentCamera::Pdf(const RayP &ray, MaskP active) const
    {
        // Solid angle density 1 / (2*pi^2*sin(theta)) with theta recovered from the
        // camera space direction's y component.
        const Vector3fP dCam = normalize(m_worldToCamera * ray.d);
        const FloatP cosTheta = clamp(dCam.y(), FloatP(-1.f), FloatP(1.f));
        const FloatP sinTheta =
            sqrt(max(FloatP(0.f), FloatP(1.f) - cosTheta * cosTheta));
        const FloatP denom =
            max(FloatP(2.f) * PI * PI * sinTheta, FloatP(EPS_DENOM));
        return select(active, FloatP(1.f) / denom, FloatP(0.f));
    }

    MaskP EnvironmentCamera::Project(const Vector3fP &dirWorld, FloatP *x,
                                     FloatP *y, FloatP *We, FloatP *cosCam,
                                     MaskP active, const Point3fP &) const
    {
        // Inverse of GenerateRay, to recover spherical angles from the
        // camera space direction.
        const Vector3fP w = normalize(m_worldToCamera * dirWorld);
        const FloatP cosTheta = min(FloatP(1.f), w.y());
        const FloatP theta = acos(cosTheta);
        enoki::masked(*y, active) = theta * FloatP(float(m_yRes)) * INVPI;

        const FloatP sinTheta =
            sqrt(clamp(FloatP(1.f) - cosTheta * cosTheta, FloatP(1e-5f),
                       FloatP(1.f)));
        const FloatP cosPhi = clamp(-w.z() / sinTheta, FloatP(-1.f), FloatP(1.f));
        const FloatP phi = acos(cosPhi);
        // Legacy w.x >= 0 -> (2pi - phi), else phi.
        const FloatP az = select(w.x() >= FloatP(0.f),
                                 FloatP(2.f) * PI - phi, phi);
        enoki::masked(*x, active) = az * FloatP(float(m_xRes)) * INV_TWOPI;

        enoki::masked(*cosCam, active) = FloatP(1.f);
        const FloatP denom =
            max(FloatP(2.f) * PI * PI * sinTheta, FloatP(EPS_DENOM));
        enoki::masked(*We, active) = FloatP(1.f) / denom;

        return active && (*x >= FloatP(0.f)) && (*x < FloatP(float(m_xRes))) &&
               (*y >= FloatP(0.f)) && (*y < FloatP(float(m_yRes)));
    }

    bool EnvironmentCamera::OriginPoint(Point3f *out) const
    {
        alignas(64) float x[PACKET_WIDTH], y[PACKET_WIDTH], z[PACKET_WIDTH];
        enoki::store_unaligned(x, m_pos.x());
        enoki::store_unaligned(y, m_pos.y());
        enoki::store_unaligned(z, m_pos.z());
        *out = Point3f(x[0], y[0], z[0]);
        return true;
    }

    std::shared_ptr<Camera> EnvironmentCamera::CreateCamera(
        const PluginContext &ctx)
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

        // Accepted for scene file compatibility but inert.
        params.FindOneFloat("shutterclose", 1.f);
        const std::string shutterDistribution =
            params.FindOneString("shutterdistribution", "uniform");
        if (shutterDistribution != "uniform" &&
            shutterDistribution != "gaussian")
        {
            LOG(LUX_WARNING, LUX_BADTOKEN)
                << "Distribution '" << shutterDistribution
                << "' for environment camera shutter sampling unknown. "
                << "Using \"uniform\".";
        }
        params.FindOneFloat("lensradius", 0.f);
        params.FindOneFloat("focaldistance", 1e30f);
        const float frame = params.FindOneFloat(
            "frameaspectratio", float(xRes) / float(yRes));
        (void)frame; // screen window is unused by an environment camera
        std::uint32_t swi = 0;
        params.FindFloat("screenwindow", &swi);

        return std::make_shared<EnvironmentCamera>(ctx.transform, hither, yon,
                                                   shutterOpen, xRes, yRes);
    }

    LUX2_REGISTER_CAMERA(EnvironmentCamera, "environment");

} // namespace lux2
