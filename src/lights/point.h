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

#ifndef LUX2_LIGHT_POINT_H
#define LUX2_LIGHT_POINT_H

#include "core/bsdf.h"
#include "core/light.h"
#include "core/texture.h"
#include "core/math/math.h"
#include "core/math/vecp.h"

#include <memory>

namespace lux2
{

    struct PluginContext;

    // Isotropic point light, a positional delta emitter.
    class PointLight : public Light
    {
    public:
        // power/efficacy normalize emission to a luminous flux.
        PointLight(std::shared_ptr<ColorTexture> L, float baseGain,
                   float power, float efficacy, const Point3f &worldPos);

        uint32_t flags() const override
        {
            // Delta lights emit into every lobe for MIS weighting.
            return uint32_t(BSDFType::All);
        }
        bool IsInfinite() const override { return false; }
        bool IsDeltaPosition() const override { return true; }
        UInt group() const override { return m_group; }

        // Total emitted luminous flux.
        float Power() const override;

        // A point has no surface.
        SWCSpectrumP Le(const RayP &, MaskP) const override
        {
            return SWCSpectrumP(0.f);
        }
        SWCSpectrumP Le(const DifferentialGeometryP &,
                        const SpectrumWavelengthsP &, const Vector3fP &,
                        MaskP) const override
        {
            return SWCSpectrumP(0.f);
        }

        MaskP Sample_Li(const SpectrumWavelengthsP &sw, const Point3fP &p,
                       const Normal3fP &n, const FloatP &u0, const FloatP &u1,
                       const FloatP &u2, Point3fP *lightP, Vector3fP *wi,
                       Normal3fP *lightN, FloatP *pdf, SWCSpectrumP *LeOut,
                       MaskP receiverHasNormal = MaskP(true),
                       MaskP active = MaskP(true)) const override;

        // Dirac positional light without solid angle density.
        FloatP Pdf_L(const Point3fP &, const Normal3fP &, const Point3fP &,
                     const Normal3fP &, MaskP = MaskP(true),
                     MaskP = MaskP(true)) const override
        {
            return FloatP(0.f);
        }

        // Solid angle density 1/(4pi) along any direction.
        FloatP Pdf_LeDir(const Vector3fP &, MaskP active) const override
        {
            return select(active, FloatP(INV_FOURPI), FloatP(0.f));
        }

        // Isotropic emission BSDF pdfArea = 1.
        MaskP Sample_Le(const SpectrumWavelengthsP &sw,
                        const FloatP &u0, const FloatP &u1, const FloatP &u2,
                        BSDFPtr *bsdf, DifferentialGeometryP *dg,
                        FloatP *pdfArea, SWCSpectrumP *Le,
                        MaskP active = MaskP(true)) const override;

        static std::shared_ptr<Light> CreateLight(const PluginContext &ctx);

        bool OriginPoint(Point3f *out) const override
        {
            *out = m_pos;
            return true;
        }

    private:
        std::shared_ptr<ColorTexture> m_L;
        float m_gain;  // effective = baseGain * photometric normalization
        Point3f m_pos; // world space position

        // Isotropic over the sphere, f = 1.
        class PointEmissionBSDF final : public BSDF
        {
        public:
            uint32_t flags() const override
            {
                return uint32_t(BSDFType::DiffuseReflection);
            }
            void SampleF(const SpectrumWavelengthsP &sw, const Vector3fP &wo,
                         const DifferentialGeometryP &dg, const FloatP &u0,
                         const FloatP &u1, const FloatP &u2, BSDFSampleP *s,
                         TransportMode mode, uint32_t typeMask,
                         MaskP active) const override;
            FloatP Pdf(const SpectrumWavelengthsP &sw, const Vector3fP &wi,
                       const Vector3fP &wo, const DifferentialGeometryP &dg,
                       uint32_t typeMask, TransportMode mode,
                       MaskP active) const override;
            void Eval(const SpectrumWavelengthsP &sw, const Vector3fP &wi,
                      const Vector3fP &wo, const DifferentialGeometryP &dg,
                      TransportMode mode, BSDFEvalP *out, uint32_t typeMask,
                      MaskP active) const override;
            ENOKI_CALL_SUPPORT_FRIEND()
        };
        static const PointEmissionBSDF g_emit;
    };

} // namespace lux2

#endif // LUX2_LIGHT_POINT_H
