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

#ifndef LUX2_LIGHT_INFINITE_H
#define LUX2_LIGHT_INFINITE_H

#include "core/light.h"
#include "core/math/transform.h"
#include "core/mipmap.h"
#include "core/mcdistribution.h"

#include <memory>

namespace lux2
{

    struct PluginContext;

    // Environment ("hemispherical") light is a direction-dependent emitter at infinity.
    class InfiniteLight : public Light
    {
    public:
        // distrib == nullptr -> uniform sphere sampling ("infinite"). A set
        // distribution -> luminance importance sampling ("infinitesample").
        InfiniteLight(const RGBColorP &tint, std::shared_ptr<MIPMap> map,
                      float gain, float gamma, const Transform &worldToLight,
                      std::shared_ptr<const Distribution2D> distrib = nullptr);

        uint32_t flags() const override
        {
            // Environment illumination is weighted as a diffuse lobe.
            return uint32_t(BSDFType::DiffuseReflection);
        }
        bool IsInfinite() const override { return true; }
        UInt group() const override { return m_group; }

        // Radiance arriving along the escape ray's direction.
        SWCSpectrumP Le(const RayP &ray,
                        MaskP active = MaskP(true)) const override;

        // wo is the arrival direction (-ray.d); look up by direction, ignoring
        // the (meaningless) surface uv.
        SWCSpectrumP Le(const DifferentialGeometryP &dg,
                        const SpectrumWavelengthsP &sw, const Vector3fP &wo,
                        MaskP active = MaskP(true)) const override;

        MaskP Sample_Li(const SpectrumWavelengthsP &sw, const Point3fP &p,
                        const Normal3fP &n, const FloatP &u0, const FloatP &u1,
                        const FloatP &u2, Point3fP *lightP, Vector3fP *wi,
                        Normal3fP *lightN, FloatP *pdf, SWCSpectrumP *LeOut,
                        MaskP receiverHasNormal = MaskP(true),
                        MaskP active = MaskP(true)) const override;

        // Uniform solid angle density independent of lightP/lightN.
        FloatP Pdf_L(const Point3fP &p, const Normal3fP &n,
                     const Point3fP &lightP, const Normal3fP &lightN,
                     MaskP receiverHasNormal = MaskP(true),
                     MaskP active = MaskP(true)) const override;

        // Direction-aware density for escape MIS.
        FloatP Pdf_Escape(const Point3fP &p, const Normal3fP &n,
                          const Vector3fP &wi, MaskP recvHasN,
                          MaskP active) const override;

        // Inject the scene world radius so Power()'s env-sphere area term is
        // correct (Power() has no Scene argument).
        void SetWorldRadius(float r) { m_worldRadius = r; }

        // Total emitted luminous flux Y * pi * 4pi * R^2 * mapMean.
        float Power() const override;

        static std::shared_ptr<Light> CreateLight(const PluginContext &ctx);

        // Same parse path as CreateLight but builds the luminance distribution
        // (registered as "infinitesample").
        static std::shared_ptr<Light>
        CreateImportanceSampled(const PluginContext &ctx);

        // Build the uv importance grid from gamma-shaped WMean / pdfMap,
        // downscaled to ~maxRes (legacy imapmaxresolution).
        static std::shared_ptr<const Distribution2D>
        BuildDistribution(const MIPMap &map, float gamma, uint32_t maxRes);

    private:
        // Evaluate the environment along a world space direction.
        SWCSpectrumP EvalDir(const Vector3fP &wWorld,
                             const SpectrumWavelengthsP &sw,
                             MaskP active) const;

        // Grid average the gamma shaped WMean over the map (1 if no map).
        float ComputeMapMean() const;

        // Direction density along a world direction.
        FloatP DirPdf(const Vector3fP &wWorld, MaskP active) const;

        RGBColorP m_tint;               // "L" color (default white)
        std::shared_ptr<MIPMap> m_map;  // latlong HDR map, null if constant
        float m_gain;
        float m_gamma;
        Transform m_worldToLight;
        float m_meanY = 1.f;            // mean illuminance Y (tint * gain * mapMean)
        float m_worldRadius = 1.f;      // injected from the scene world bound
        std::shared_ptr<const Distribution2D>
            m_distrib; // null => uniform sphere sampling
    };

} // namespace lux2

#endif // LUX2_LIGHT_INFINITE_H
