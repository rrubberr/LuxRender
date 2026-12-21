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

#include "textures/cloud.h"

#include "core/math/math.h"
#include "core/noise.h"
#include "core/paramset.h"
#include "core/register.h"
#include "textures/noise_bump.h"

#include <enoki/array.h>
#include <cmath>
#include <random>

namespace lux2
{
    namespace
    {
        // Rotate a scalar vector about Y then Z.
        inline void RotY(float deg, float *x, float *y, float *z)
        {
            const float r = Radians(deg);
            const float c = std::cos(r), s = std::sin(r);
            const float nx = c * (*x) + s * (*z);
            const float nz = -s * (*x) + c * (*z);
            *x = nx;
            *z = nz;
        }
        inline void RotZ(float deg, float *x, float *y, float *z)
        {
            const float r = Radians(deg);
            const float c = std::cos(r), s = std::sin(r);
            const float nx = c * (*x) - s * (*y);
            const float ny = s * (*x) + c * (*y);
            *x = nx;
            *y = ny;
        }
    } // namespace

    CloudTexture::CloudTexture(float radius, float noiseScale,
                               float turbulenceAmount, float sharpness,
                               float variability, float baseFlatness, int octaves,
                               float omega, float noiseOffset, int numSpheres,
                               float sphereSize, const TextureMapping3D &map)
        : m_sphereCentre(FloatP(kSphereCentreX), FloatP(kSphereCentreY),
                         FloatP(kSphereCentreZ)),
          m_radius(radius), m_numSpheres(numSpheres), m_sphereSize(sphereSize),
          m_sharpness(sharpness), m_baseFlatness(baseFlatness),
          m_variability(variability), m_omega(omega), m_firstNoiseScale(noiseScale),
          m_noiseOffset(noiseOffset), m_turbulenceAmount(turbulenceAmount),
          m_numOctaves(octaves), m_map(map)
    {
        m_cumulus = numSpheres > 0;
        m_baseFadeDistance = 1.f - baseFlatness;

        if (m_cumulus)
        {
            // Scalar RNG for the cumulus layout.
            std::mt19937 rng(static_cast<unsigned>(noiseOffset * 4294967295.f) ^
                             0x9E3779B9u);
            auto CloudRand = [&rng](int resolution) {
                return float(rng() % unsigned(resolution)) / float(resolution);
            };

            m_spheres.resize(size_t(numSpheres));
            for (int i = 0; i < numSpheres; ++i)
            {
                CumulusSphere &sp = m_spheres[size_t(i)];
                sp.radius = (CloudRand(10) / 2.f + 0.5f) * sphereSize;

                float ex = radius / 2.f * CloudRand(1000), ey = 0.f, ez = 0.f;
                const float angley = -180.f * CloudRand(1000);
                const float anglez = 360.f * CloudRand(1000);
                RotY(angley, &ex, &ey, &ez);
                RotZ(anglez, &ex, &ey, &ez);

                float px = kSphereCentreX + ex, py = kSphereCentreY + ey,
                      pz = kSphereCentreZ + ez;

                // finalPosition += Turbulence(finalPosition + (offset*4,0,0),
                // radius*0.7, 2) * radius * 1.5.
                const Point3fP q{FloatP(px + noiseOffset * 4.f), FloatP(py),
                                 FloatP(pz)};
                const Vector3fP turb = TurbulenceVec(q, radius * 0.7f, 2);
                px += turb.x()[0] * radius * 1.5f;
                py += turb.y()[0] * radius * 1.5f;
                pz += turb.z()[0] * radius * 1.5f;

                sp.x = px;
                sp.y = py;
                sp.z = pz;
            }
        }
    }

    FloatP CloudTexture::CloudNoise(const Point3fP &p, float omegaValue,
                                    int octaves) const
    {
        return noise::FBm(p, omegaValue, octaves);
    }

    FloatP CloudTexture::NoiseMask(const Point3fP &p) const
    {
        const Point3fP c{FloatP(1.4f / m_radius) * p.x(),
                         FloatP(1.4f / m_radius) * p.y(),
                         FloatP(1.4f / m_radius) * p.z()};
        return CloudNoise(c, m_omega, 1);
    }

    Vector3fP CloudTexture::TurbulenceVec(const Point3fP &p, float noiseScale,
                                          int octaves) const
    {
        const Point3fP c0{p.x() / FloatP(noiseScale), p.y() / FloatP(noiseScale),
                          p.z() / FloatP(noiseScale)};
        const FloatP off(m_noiseOffset);
        const Point3fP c1{c0.x() + off, c0.y() + off, c0.z() + off};
        const Point3fP c2{c1.x() + off, c1.y() + off, c1.z() + off};

        FloatP noiseAmount(1.f);
        if (m_variability < 1.f)
        {
            const Point3fP mp{p.x() + FloatP(m_noiseOffset * 4.f), p.y(), p.z()};
            const FloatP mask = NoiseMask(mp);
            noiseAmount = FloatP(1.f - m_variability) +
                          FloatP(m_variability) * mask; // Lerp(var, 1, mask)
        }
        noiseAmount = clamp(noiseAmount, FloatP(0.f), FloatP(1.f));

        FloatP tx = CloudNoise(c0, m_omega, octaves) - FloatP(0.15f);
        FloatP ty = CloudNoise(c1, m_omega, octaves) - FloatP(0.15f);
        FloatP tz = -CloudNoise(c2, m_omega, octaves);

        // Base fade below centre + baseFadeDistance, scale z by height ratio.
        const FloatP cz(kSphereCentreZ);
        const FloatP bfd(m_baseFadeDistance);
        const MaskP nearBase = p.z() < (cz + bfd);
        const FloatP zScale = (p.z() - cz) / (FloatP(2.f) * bfd);
        tz = select(nearBase, tz * zScale, tz);

        return Vector3fP{tx * noiseAmount, ty * noiseAmount, tz * noiseAmount};
    }

    FloatP CloudTexture::CloudShape(const Point3fP &p) const
    {
        if (m_cumulus)
        {
            MaskP inside(false);
            for (const CumulusSphere &sp : m_spheres)
            {
                const Vector3fP d{p.x() - FloatP(sp.x), p.y() - FloatP(sp.y),
                                  p.z() - FloatP(sp.z)};
                inside |= dot(d, d) < FloatP(sp.radius * sp.radius);
            }
            return select(inside, FloatP(1.f), FloatP(0.f));
        }

        const Vector3fP fromCentre{p.x() - FloatP(kSphereCentreX),
                                   p.y() - FloatP(kSphereCentreY),
                                   p.z() - FloatP(kSphereCentreZ)};
        FloatP amount = FloatP(1.f) - enoki::sqrt(dot(fromCentre, fromCentre)) /
                                    FloatP(m_radius);

        const FloatP cz(kSphereCentreZ);
        const FloatP bfd(m_baseFadeDistance);
        const MaskP below = p.z() < cz;
        const MaskP veryBelow = p.z() < (cz - FloatP(m_radius * 0.4f));
        const FloatP fade =
            FloatP(1.f) -
            enoki::cos((fromCentre.z() + bfd) / bfd * FloatP(PI * 0.5f));
        amount = select(below, amount * fade, amount);
        amount = select(veryBelow, FloatP(0.f), amount);
        return max(amount, FloatP(0.f));
    }

    FloatP CloudTexture::Evaluate(const DifferentialGeometryP &dg,
                                  const SpectrumWavelengthsP & /*sw*/,
                                  MaskP active) const
    {
        const Point3fP P = m_map.Map(dg, active);
        const Vector3fP turb = TurbulenceVec(P, m_firstNoiseScale, m_numOctaves);
        const Point3fP displaced{P.x() + FloatP(m_turbulenceAmount) * turb.x(),
                                 P.y() + FloatP(m_turbulenceAmount) * turb.y(),
                                 P.z() + FloatP(m_turbulenceAmount) * turb.z()};
        const FloatP amount = CloudShape(displaced);
        // powf(amount * powf(10, .7), sharpness)
        const FloatP scaled = amount * FloatP(std::pow(10.f, .7f));
        const FloatP finalValue = enoki::pow(scaled, FloatP(m_sharpness));
        return min(finalValue, FloatP(1.f));
    }

    void CloudTexture::GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                              FloatP *dv) const
    {
        GenericBumpDuv(
            [&](const DifferentialGeometryP &d) {
                return Evaluate(d, SpectrumWavelengthsP());
            },
            dg, du, dv);
    }

    std::shared_ptr<FloatTexture> CloudTexture::CreateFloatTexture(
        const PluginContext &ctx)
    {
        const ParamSet &p = ctx.Params();
        return std::make_shared<CloudTexture>(
            p.FindOneFloat("radius", 0.5f), p.FindOneFloat("noisescale", 0.5f),
            p.FindOneFloat("turbulence", 0.01f),
            p.FindOneFloat("sharpness", 6.0f),
            p.FindOneFloat("variability", 0.9f),
            p.FindOneFloat("baseflatness", 0.8f), p.FindOneInt("octaves", 1),
            p.FindOneFloat("omega", 0.75f), p.FindOneFloat("noiseoffset", 0.f),
            p.FindOneInt("spheres", 0), p.FindOneFloat("spheresize", 0.15f),
            TextureMapping3D::FromParams(ctx.transform, p, ctx.geomXforms));
    }

    LUX2_REGISTER_FLOAT_TEXTURE(CloudTexture, "cloud");

} // namespace lux2
