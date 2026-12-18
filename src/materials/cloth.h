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

#ifndef LUX2_MATERIAL_CLOTH_H
#define LUX2_MATERIAL_CLOTH_H

#include "core/bsdf.h"
#include "core/bsdf_type.h"
#include "core/bump_util.h"
#include "core/material.h"
#include "core/texture.h"

#include <memory>
#include <string>
#include <vector>

namespace lux2
{

    class PluginContext;

    class ClothMaterial : public Material, public BSDF
    {
    public:
        // One yarn entry of a weave pattern.
        struct Yarn
        {
            float psi;      // fibre twist angle (radians); 0 => filament
            float umax;     // maximum inclination angle (radians)
            float kappa;    // spine curvature parameter
            float width;    // segment rectangle width
            float length;   // segment rectangle length
            float centerU;  // yarn centre in tile coordinates
            float centerV;
            bool warp;      // true => Warp, false => Weft
        };

        // A resolved weave pattern.
        struct WeaveData
        {
            float alpha = 0.f;  // uniform scattering parameter
            float beta = 0.f;   // forward scattering concentration
            float ss = 0.f;     // filament smoothing [0,1)
            float hWidth = 0.f; // highlight width
            float warpArea = 1.f;
            float weftArea = 1.f;
            int tileWidth = 1;
            int tileHeight = 1;
            // Noise related parameters (radians for the inclination slopes).
            float dWarpUmaxOverDWarp = 0.f;
            float dWarpUmaxOverDWeft = 0.f;
            float dWeftUmaxOverDWarp = 0.f;
            float dWeftUmaxOverDWeft = 0.f;
            float fineness = 0.f;
            float period = 0.f;
            float repeatU = 100.f;
            float repeatV = 100.f;

            std::vector<int> pattern; // tileWidth * tileHeight, 1-based yarn ids
            std::vector<Yarn> yarns;
        };

        ClothMaterial(std::shared_ptr<ColorTexture> warpKd,
                      std::shared_ptr<ColorTexture> warpKs,
                      std::shared_ptr<ColorTexture> weftKd,
                      std::shared_ptr<ColorTexture> weftKs, WeaveData weave,
                      std::shared_ptr<FloatTexture> bumpMap = nullptr, float energyCap = 0.f);

        // Legacy Lambertian lobe is DiffuseReflection, Irawan lobe is
        // GlossyReflection; both are two sided reflections.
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

        FloatP Pdf(const SpectrumWavelengthsP &sw, const Vector3fP &wi,
                   const Vector3fP &wo, const DifferentialGeometryP &dg,
                   uint32_t typeMask, TransportMode,
                   MaskP active) const override;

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
        std::shared_ptr<ColorTexture> m_warpKd, m_warpKs, m_weftKd, m_weftKs;
        WeaveData m_weave;
        float m_specularNormalization = 0.f;
        std::shared_ptr<FloatTexture> m_bumpMap;
        // Biased cap on throughput f (0 = off).
        float m_energyCap;

        // Flattened yarn properties so the lookup can gather them directly.
        std::vector<float> m_yPsi, m_yUmax, m_yKappa, m_yWidth, m_yLength,
            m_yCenterU, m_yCenterV, m_yWarp;
    };

} // namespace lux2

#endif // LUX2_MATERIAL_CLOTH_H
