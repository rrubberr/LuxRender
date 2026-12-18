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

#ifndef LUX2_MATERIAL_MATTE_TRANSLUCENT_H
#define LUX2_MATERIAL_MATTE_TRANSLUCENT_H

#include "core/material.h"
#include "core/bsdf.h"
#include "core/bsdf_type.h"
#include "core/bump_util.h"
#include "core/math/math.h"
#include "core/sampling.h"
#include "core/texture.h"

#include <memory>

namespace lux2
{

    class PluginContext;

    // MatteTranslucent is a matte diffuse lobe paired with a thin sheet
    // diffuse transmission lobe (legacy MultiBSDF of Lambertian/OrenNayar and
    // BRDFToBTDF(Lambertian/OrenNayar) with etai == etat).

    class MatteTranslucentMaterial : public Material, public BSDF
    {
    public:
        MatteTranslucentMaterial(std::shared_ptr<ColorTexture> kr,
                                 std::shared_ptr<ColorTexture> kt,
                                 std::shared_ptr<FloatTexture> sigma,
                                 bool energyConserving, std::shared_ptr<FloatTexture> bumpMap = nullptr,
                                 float energyCap = 0.f)
            : m_Kr(std::move(kr)), m_Kt(std::move(kt)),
              m_sigma(std::move(sigma)), m_energyConserving(energyConserving),
              m_bumpMap(std::move(bumpMap)), m_energyCap(energyCap)
        {
        }

        uint32_t flags() const override
        {
            return uint32_t(BSDFType::DiffuseReflection) |
                   uint32_t(BSDFType::DiffuseTransmission) |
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

        // Weight normalized mixture of the reflection and transmission cosine
        // densities (legacy MultiBSDF::Pdf).
        FloatP Pdf(const SpectrumWavelengthsP &sw, const Vector3fP &wi,
                   const Vector3fP &wo, const DifferentialGeometryP &dg,
                   uint32_t, TransportMode, MaskP active) const override;

        // Legacy MultiBSDF::F(reverse=true) st > 0 evaluates the reflection
        // lobe F, st < 0 the BRDFToBTDF F. Both carry |cos(light)|.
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
        // lordcrc clamp R, Kt (with optional energy conserving), and the
        // Oren-Nayar coefficients from a [0,90] clamped sigma texture.
        void coefficients(const DifferentialGeometryP &dg,
                          const SpectrumWavelengthsP &sw, MaskP active,
                          SWCSpectrumP *R, SWCSpectrumP *T,
                          FloatP *A, FloatP *B) const;

        std::shared_ptr<ColorTexture> m_Kr;
        std::shared_ptr<ColorTexture> m_Kt;
        std::shared_ptr<FloatTexture> m_sigma;
        bool m_energyConserving;
        std::shared_ptr<FloatTexture> m_bumpMap;
        // Biased cap on throughput f (0 = off).
        float m_energyCap;
    };

} // namespace lux2

#endif // LUX2_MATERIAL_MATTE_TRANSLUCENT_H
