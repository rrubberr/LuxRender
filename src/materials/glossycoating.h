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

#ifndef LUX2_MATERIAL_GLOSSYCOATING_H
#define LUX2_MATERIAL_GLOSSYCOATING_H

#include "core/bsdf.h"
#include "core/bsdf_type.h"
#include "core/material.h"
#include "core/texture.h"

#include <memory>

namespace lux2
{

    class PluginContext;

    // A Schlick microfacet coating layered over an arbitrary named base material.
    class GlossyCoatingMaterial : public Material, public BSDF
    {
    public:
        GlossyCoatingMaterial(std::shared_ptr<Material> base,
                              std::shared_ptr<ColorTexture> Ks,
                              std::shared_ptr<ColorTexture> Ka,
                              std::shared_ptr<FloatTexture> index,
                              std::shared_ptr<FloatTexture> depth,
                              std::shared_ptr<FloatTexture> nu,
                              std::shared_ptr<FloatTexture> nv,
                              bool multibounce, float energyCap = 0.f)
            : m_base(std::move(base)), m_Ks(std::move(Ks)), m_Ka(std::move(Ka)),
              m_index(std::move(index)), m_depth(std::move(depth)),
              m_nu(std::move(nu)), m_nv(std::move(nv)),
              m_multibounce(multibounce), m_energyCap(energyCap)
        {
        }

        uint32_t flags() const override
        {
            return m_base->flags() | uint32_t(BSDFType::GlossyReflection);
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

        // Mixture density of wBase * base->Pdf + wCoating * coating pdf.
        FloatP Pdf(const SpectrumWavelengthsP &sw, const Vector3fP &wi,
                   const Vector3fP &wo, const DifferentialGeometryP &dg,
                   uint32_t typeMask, TransportMode mode,
                   MaskP active) const override;

        // Legacy SchlickBSDF::F: coating + absorption-filtered base F.
        void Eval(const SpectrumWavelengthsP &sw, const Vector3fP &wi,
                  const Vector3fP &wo, const DifferentialGeometryP &dg,
                  TransportMode mode, BSDFEvalP *out,
                  uint32_t typeMask, MaskP active) const override;

        // The coating layer carries no bump; defer to the base.
        void ApplyBump(DifferentialGeometryP *dg, MaskP active) const override;

        static std::shared_ptr<Material> CreateMaterial(const PluginContext &ctx);

    private:
        std::shared_ptr<Material> m_base;
        std::shared_ptr<ColorTexture> m_Ks;
        std::shared_ptr<ColorTexture> m_Ka;
        std::shared_ptr<FloatTexture> m_index;
        std::shared_ptr<FloatTexture> m_depth;
        std::shared_ptr<FloatTexture> m_nu;
        std::shared_ptr<FloatTexture> m_nv;
        bool m_multibounce;
        // Biased cap on throughput f (0 = off).
        float m_energyCap;
    };

} // namespace lux2

#endif // LUX2_MATERIAL_GLOSSYCOATING_H
