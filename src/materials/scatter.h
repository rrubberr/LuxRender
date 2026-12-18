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

#ifndef LUX2_MATERIAL_SCATTER_H
#define LUX2_MATERIAL_SCATTER_H

#include "core/material.h"
#include "core/bsdf.h"
#include "core/bsdf_type.h"
#include "core/bump_util.h"
#include "core/texture.h"

#include <memory>

namespace lux2
{

    class PluginContext;

    // Scatter is a spherical Schlick phase lobe applied to a surface.
    class ScatterMaterial : public Material, public BSDF
    {
    public:
        ScatterMaterial(std::shared_ptr<ColorTexture> Kd,
                        std::shared_ptr<FloatTexture> g, std::shared_ptr<FloatTexture> bumpMap = nullptr,
                        float energyCap = 0.f)
            : m_Kd(std::move(Kd)), m_g(std::move(g)),
              m_bumpMap(std::move(bumpMap)), m_energyCap(energyCap)
        {
        }

        // Twp sided diffuse.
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

        // Legacy SchlickScatter::Pdf with phase density, symmetric, no side test.
        FloatP Pdf(const SpectrumWavelengthsP &sw, const Vector3fP &wi,
                   const Vector3fP &wo, const DifferentialGeometryP &dg,
                   uint32_t typeMask, TransportMode,
                   MaskP active) const override;

        // Legacy SchlickScatter::F: raw phase value (no |cos|, no Jacobian).
        void Eval(const SpectrumWavelengthsP &sw, const Vector3fP &wi,
                  const Vector3fP &wo, const DifferentialGeometryP &dg,
                  TransportMode mode, BSDFEvalP *out, uint32_t typeMask,
                  MaskP active) const override;

        void ApplyBump(DifferentialGeometryP *dg, MaskP active) const override
        {
            applyBump(m_bumpMap.get(), dg, active);
        }


        static std::shared_ptr<Material> CreateMaterial(const PluginContext &ctx);

    private:
        // R = Kd (no clamp, matching legacy GetBSDF) and Schlick k from the
        // [-1,1]-clamped g texture.
        void coefficients(const DifferentialGeometryP &dg,
                          const SpectrumWavelengthsP &sw, MaskP active,
                          SWCSpectrumP *R, FloatP *k) const;

        std::shared_ptr<ColorTexture> m_Kd;
        std::shared_ptr<FloatTexture> m_g;
        std::shared_ptr<FloatTexture> m_bumpMap;
        // Biased cap on throughput f (0 = off).
        float m_energyCap;
    };

} // namespace lux2

#endif // LUX2_MATERIAL_SCATTER_H
