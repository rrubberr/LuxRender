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

#ifndef LUX2_MATERIAL_VELVET_H
#define LUX2_MATERIAL_VELVET_H

#include "core/bsdf.h"
#include "core/bsdf_type.h"
#include "core/bump_util.h"
#include "core/material.h"
#include "core/math/math.h"
#include "core/sampling.h"
#include "core/texture.h"

#include <memory>

namespace lux2
{

    class PluginContext;

    // Velvet appearance.
    class VelvetMaterial : public Material, public BSDF
    {
    public:
        VelvetMaterial(std::shared_ptr<ColorTexture> Kd,
                       std::shared_ptr<FloatTexture> p1,
                       std::shared_ptr<FloatTexture> p2,
                       std::shared_ptr<FloatTexture> p3,
                       std::shared_ptr<FloatTexture> thickness,
                       std::shared_ptr<FloatTexture> bumpMap = nullptr, float energyCap = 0.f)
            : m_Kd(std::move(Kd)), m_P1(std::move(p1)), m_P2(std::move(p2)),
              m_P3(std::move(p3)), m_thickness(std::move(thickness)),
              m_bumpMap(std::move(bumpMap)), m_energyCap(energyCap)
        {
        }

        uint32_t flags() const override
        {
            return uint32_t(BSDFType::DiffuseReflection) |
                   uint32_t(BSDFType::FrontSide) |
                   uint32_t(BSDFType::BackSide);
        }

        const BSDF *GetBSDF(const DifferentialGeometryP &) const override
        {
            return this;
        }

        void SampleF(const SpectrumWavelengthsP &sw, const Vector3fP &wo,
                     const DifferentialGeometryP &dg, const FloatP &u0,
                     const FloatP &u1, const FloatP &u2, BSDFSampleP *sample,
                     TransportMode mode, uint32_t typeMask,
                     MaskP active) const override;

        // Legacy BxDF::Pdf cosine density of SameHemisphere ? |cos(wi)| * INVPI: 0.
        FloatP Pdf(const SpectrumWavelengthsP &, const Vector3fP &wi,
                   const Vector3fP &wo, const DifferentialGeometryP &dg,
                   uint32_t, TransportMode, MaskP) const override
        {
            return select(sameHemisphere(wo, wi, dg.n),
                          abs(dot(wi, dg.n)) * INVPI, FloatP(0.f));
        }

        // Legacy Asperity F() is non-empty, so velvet contributes to NEE.
        void Eval(const SpectrumWavelengthsP &sw, const Vector3fP &wi,
                  const Vector3fP &wo, const DifferentialGeometryP &dg,
                  TransportMode mode, BSDFEvalP *out,
                  uint32_t typeMask, MaskP active) const override;

        void ApplyBump(DifferentialGeometryP *dg, MaskP active) const override
        {
            applyBump(m_bumpMap.get(), dg, active);
        }


        static std::shared_ptr<Material> CreateMaterial(const PluginContext &ctx);

    private:
        // Textures resolved and clamped as legacy GetBSDF does: Kd in [0,1],
        // p1/p2/p3 in [-100,100], thickness (delta) in [0,1].
        void coefficients(const DifferentialGeometryP &dg,
                          const SpectrumWavelengthsP &sw, MaskP active,
                          SWCSpectrumP *R, FloatP *A1, FloatP *A2, FloatP *A3,
                          FloatP *delta) const;

        std::shared_ptr<ColorTexture> m_Kd;
        std::shared_ptr<FloatTexture> m_P1, m_P2, m_P3, m_thickness;
        std::shared_ptr<FloatTexture> m_bumpMap;
        // Biased cap on throughput f (0 = off).
        float m_energyCap;
    };

} // namespace lux2

#endif // LUX2_MATERIAL_VELVET_H
