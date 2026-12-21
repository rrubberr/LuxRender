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

#ifndef LUX2_TEXTURE_CLOUD_H
#define LUX2_TEXTURE_CLOUD_H

#include "core/texture.h"
#include "core/texture_mapping.h"

#include <vector>

namespace lux2
{
    class PluginContext;

    // Cloud texture is a hemispherical (or cumulus) cloud shape displaced by a
    // vector turbulence field.
    class CloudTexture : public FloatTexture
    {
    public:
        CloudTexture(float radius, float noiseScale, float turbulenceAmount,
                     float sharpness, float variability, float baseFlatness,
                     int octaves, float omega, float noiseOffset, int numSpheres,
                     float sphereSize, const TextureMapping3D &map);

        FloatP Evaluate(const DifferentialGeometryP &dg,
                        const SpectrumWavelengthsP &sw,
                        MaskP active = MaskP(true)) const override;

        void GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                    FloatP *dv) const override;

        static std::shared_ptr<FloatTexture> CreateFloatTexture(
            const PluginContext &ctx);

    private:
        struct CumulusSphere
        {
            float x, y, z, radius;
        };

        // CloudNoise == core FBm.
        FloatP CloudNoise(const Point3fP &p, float omegaValue, int octaves) const;
        FloatP NoiseMask(const Point3fP &p) const;
        Vector3fP TurbulenceVec(const Point3fP &p, float noiseScale,
                                int octaves) const;
        FloatP CloudShape(const Point3fP &p) const;

        // Centre of the main hemisphere shape.
        static constexpr float kSphereCentreX = .5f;
        static constexpr float kSphereCentreY = .5f;
        static constexpr float kSphereCentreZ = 1.f / 3.f;

        Point3fP m_sphereCentre;
        float m_radius;

        bool m_cumulus;
        int m_numSpheres;
        float m_sphereSize;
        std::vector<CumulusSphere> m_spheres;

        float m_baseFadeDistance, m_sharpness, m_baseFlatness, m_variability;
        float m_omega, m_firstNoiseScale, m_noiseOffset, m_turbulenceAmount;
        int m_numOctaves;
        TextureMapping3D m_map;
    };

} // namespace lux2

#endif // LUX2_TEXTURE_CLOUD_H
