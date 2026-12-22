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

#ifndef LUX2_MATERIAL_GLOSSY2_H
#define LUX2_MATERIAL_GLOSSY2_H

#include "core/material.h"
#include "core/bsdf.h"
#include "core/bsdf_type.h"
#include "core/bump_util.h"
#include "core/texture.h"

#include <memory>

namespace lux2
{

    class PluginContext;

    // A Schlick microfacet coating with a FresnelSlick reflectance layered
    // over a Lambertian / Oren-Nayar diffuse base, with optional absorption.

    class Glossy2Material : public Material, public BSDF
    {
    public:
        Glossy2Material(std::shared_ptr<ColorTexture> Kd,
                       std::shared_ptr<ColorTexture> Ks,
                       std::shared_ptr<ColorTexture> Ka,
                       std::shared_ptr<FloatTexture> index,
                       std::shared_ptr<FloatTexture> depth,
                       std::shared_ptr<FloatTexture> nu,
                       std::shared_ptr<FloatTexture> nv,
                       std::shared_ptr<FloatTexture> sigma, bool multibounce,
                       std::shared_ptr<FloatTexture> bumpMap = nullptr, float energyCap = 0.f)
            : m_Kd(std::move(Kd)), m_Ks(std::move(Ks)), m_Ka(std::move(Ka)),
              m_index(std::move(index)), m_depth(std::move(depth)),
              m_nu(std::move(nu)), m_nv(std::move(nv)),
              m_sigma(std::move(sigma)), m_multibounce(multibounce),
              m_bumpMap(std::move(bumpMap)), m_energyCap(energyCap)
        {
        }

        uint32_t flags() const override
        {
            return uint32_t(BSDFType::DiffuseReflection) |
                   uint32_t(BSDFType::GlossyReflection) |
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

        // Mixture solid angle density: wBase * diffuse + wCoating * Schlick.
        FloatP Pdf(const SpectrumWavelengthsP &sw, const Vector3fP &wi,
                   const Vector3fP &wo, const DifferentialGeometryP &dg,
                   uint32_t, TransportMode, MaskP active) const override;

        // Legacy SchlickBSDF::F is non-empty (coating + filtered base), so
        // glossy contributes to NEE. f carries |cos(light)|.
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
        std::shared_ptr<FloatTexture> m_sigma;
        bool m_multibounce;
        std::shared_ptr<FloatTexture> m_bumpMap;
        // Biased cap on throughput f (0 = off).
        float m_energyCap;
    };

} // namespace lux2

#endif // LUX2_MATERIAL_GLOSSY2_H
