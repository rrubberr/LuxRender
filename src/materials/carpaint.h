/***************************************************************************
 *   Copyright (C) 1998-2026 by authors (see AUTHORS.txt)                  *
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

#ifndef LUX2_MATERIAL_CARPAINT_H
#define LUX2_MATERIAL_CARPAINT_H

#include "core/bsdf.h"
#include "core/bsdf_type.h"
#include "core/bump_util.h"
#include "core/material.h"
#include "core/texture.h"

#include <memory>

namespace lux2
{

    class PluginContext;

    // Gunther et al., "Efficient Acquisition and Realistic Rendering of Car
    // Paint", 2005. Three Schlick microfacet coating layers stacked over
    // an absorbing Lambertian base.
    class CarPaintMaterial : public Material, public BSDF
    {
    public:
        CarPaintMaterial(std::shared_ptr<ColorTexture> Kd,
                         std::shared_ptr<ColorTexture> Ka,
                         std::shared_ptr<FloatTexture> depth,
                         std::shared_ptr<ColorTexture> Ks1,
                         std::shared_ptr<ColorTexture> Ks2,
                         std::shared_ptr<ColorTexture> Ks3,
                         std::shared_ptr<FloatTexture> R1,
                         std::shared_ptr<FloatTexture> R2,
                         std::shared_ptr<FloatTexture> R3,
                         std::shared_ptr<FloatTexture> M1,
                         std::shared_ptr<FloatTexture> M2,
                         std::shared_ptr<FloatTexture> M3,
                         std::shared_ptr<FloatTexture> bumpMap = nullptr, float energyCap = 0.f)
            : m_Kd(std::move(Kd)), m_Ka(std::move(Ka)),
              m_depth(std::move(depth)), m_Ks1(std::move(Ks1)),
              m_Ks2(std::move(Ks2)), m_Ks3(std::move(Ks3)),
              m_R1(std::move(R1)), m_R2(std::move(R2)), m_R3(std::move(R3)),
              m_M1(std::move(M1)), m_M2(std::move(M2)), m_M3(std::move(M3)),
              m_bumpMap(std::move(bumpMap)), m_energyCap(energyCap)
        {
        }

        // Legacy flags every lobe REFLECTION | GLOSSY, so the
        // material advertises a single glossy reflection type.
        uint32_t flags() const override
        {
            return uint32_t(BSDFType::GlossyReflection) |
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

        // Weight normalised mixture of the four lobe densities.
        FloatP Pdf(const SpectrumWavelengthsP &sw, const Vector3fP &wi,
                   const Vector3fP &wo, const DifferentialGeometryP &dg,
                   uint32_t typeMask, TransportMode,
                   MaskP active) const override;

        // Legacy lobe F()s are all nonempty, so car paint contributes to NEE.
        // f carries |cos(light)| and no ng Jacobian in Radiance mode.
        void Eval(const SpectrumWavelengthsP &sw, const Vector3fP &wi,
                  const Vector3fP &wo, const DifferentialGeometryP &dg,
                  TransportMode mode, BSDFEvalP *out,
                  uint32_t typeMask, MaskP active) const override;

        static std::shared_ptr<Material> CreateMaterial(const PluginContext &ctx);

    private:
        std::shared_ptr<ColorTexture> m_Kd, m_Ka;
        std::shared_ptr<FloatTexture> m_depth;
        std::shared_ptr<ColorTexture> m_Ks1, m_Ks2, m_Ks3;
        std::shared_ptr<FloatTexture> m_R1, m_R2, m_R3;
        std::shared_ptr<FloatTexture> m_M1, m_M2, m_M3;
        std::shared_ptr<FloatTexture> m_bumpMap;
        // Biased cap on throughput f (0 = off).
        float m_energyCap;
    };

} // namespace lux2

#endif // LUX2_MATERIAL_CARPAINT_H
