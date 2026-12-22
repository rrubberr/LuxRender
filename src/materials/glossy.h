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

#ifndef LUX2_MATERIAL_GLOSSY_H
#define LUX2_MATERIAL_GLOSSY_H

#include "core/material.h"
#include "core/bsdf.h"
#include "core/bsdf_type.h"
#include "core/bump_util.h"
#include "core/texture.h"

#include <memory>

namespace lux2
{

    class PluginContext;

    // Legacy "glossy_lossy" ("substrate", "plastic") is an S-cosine
    // filtered diffuse blended with an unshadowed Schlick microfacet.

    class GlossyMaterial : public Material, public BSDF
    {
    public:
        GlossyMaterial(std::shared_ptr<ColorTexture> Kd,
                       std::shared_ptr<ColorTexture> Ks,
                       std::shared_ptr<ColorTexture> Ka,
                       std::shared_ptr<FloatTexture> index,
                       std::shared_ptr<FloatTexture> depth,
                       std::shared_ptr<FloatTexture> nu,
                       std::shared_ptr<FloatTexture> nv,
                       std::shared_ptr<FloatTexture> bumpMap = nullptr,
                       float energyCap = 0.f)
            : m_Kd(std::move(Kd)), m_Ks(std::move(Ks)), m_Ka(std::move(Ka)),
              m_index(std::move(index)), m_depth(std::move(depth)),
              m_nu(std::move(nu)), m_nv(std::move(nv)),
              m_bumpMap(std::move(bumpMap)), m_energyCap(energyCap)
        {
        }

        uint32_t flags() const override
        {
            // Legacy BxDF type BSDF_REFLECTION | BSDF_GLOSSY.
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

        // 50/50 mixture density |wi.z|/pi + D(H)/(4|wo.H|), same hemisphere.
        FloatP Pdf(const SpectrumWavelengthsP &sw, const Vector3fP &wi,
                   const Vector3fP &wo, const DifferentialGeometryP &dg,
                   uint32_t typeMask, TransportMode, MaskP active) const override;

        // Legacy FresnelBlend::F is non-empty => NEE contributes.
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
        std::shared_ptr<ColorTexture> m_Kd;
        std::shared_ptr<ColorTexture> m_Ks;
        std::shared_ptr<ColorTexture> m_Ka;
        std::shared_ptr<FloatTexture> m_index;
        std::shared_ptr<FloatTexture> m_depth;
        std::shared_ptr<FloatTexture> m_nu;
        std::shared_ptr<FloatTexture> m_nv;
        std::shared_ptr<FloatTexture> m_bumpMap;
        // Biased cap on throughput f (0 = off).
        float m_energyCap;
    };

} // namespace lux2

#endif // LUX2_MATERIAL_GLOSSY_H
