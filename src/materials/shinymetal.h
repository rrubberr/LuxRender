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

#ifndef LUX2_MATERIAL_SHINYMETAL_H
#define LUX2_MATERIAL_SHINYMETAL_H

#include "core/bump_util.h"
#include "core/material.h"
#include "core/bsdf.h"
#include "core/bsdf_type.h"
#include "core/texture.h"

#include <memory>

namespace lux2
{

class PluginContext;

// ShinyMetal is a microfacet lobe carrying the rough conductor Fresnel
// from Ks and a delta lobe sharp conductor from Kr.

class ShinyMetalMaterial : public Material, public BSDF
{
  public:
    ShinyMetalMaterial(std::shared_ptr<ColorTexture> Kr,
                       std::shared_ptr<ColorTexture> Ks,
                       std::shared_ptr<FloatTexture> nu,
                       std::shared_ptr<FloatTexture> nv,
                       std::shared_ptr<FloatTexture> film,
                       std::shared_ptr<FloatTexture> filmindex,
                       std::shared_ptr<FloatTexture> bumpMap = nullptr,
                       float energyCap = 0.f)
        : Kr_(std::move(Kr)), Ks_(std::move(Ks)), nu_(std::move(nu)),
          nv_(std::move(nv)), film_(std::move(film)),
          filmindex_(std::move(filmindex)), bumpMap_(std::move(bumpMap)),
          energyCap_(energyCap)
    {
    }

    uint32_t
    flags() const override
    {
        return uint32_t(BSDFType::GlossyReflection)
               | uint32_t(BSDFType::SpecularReflection)
               | uint32_t(BSDFType::FrontSide) | uint32_t(BSDFType::BackSide);
    }

    const BSDF *
    GetBSDF(const DifferentialGeometryP &) const override
    {
        return this;
    }

    void SampleF(const SpectrumWavelengthsP &sw, const Vector3fP &wo,
                 const DifferentialGeometryP &dg, const FloatP &u0,
                 const FloatP &u1, const FloatP &u2, BSDFSampleP *sample,
                 TransportMode mode, uint32_t typeMask,
                 MaskP active) const override;

    // The glossy lobe contributes its Schlick density; the delta lobe
    // contributes 0.
    FloatP Pdf(const SpectrumWavelengthsP &sw, const Vector3fP &wi,
               const Vector3fP &wo, const DifferentialGeometryP &dg,
               uint32_t typeMask, TransportMode mode,
               MaskP active) const override;

    // The glossy lobe carries |cos(light)|.
    void Eval(const SpectrumWavelengthsP &sw, const Vector3fP &wi,
              const Vector3fP &wo, const DifferentialGeometryP &dg,
              TransportMode mode, BSDFEvalP *out, uint32_t typeMask,
              MaskP active) const override;

    void
    ApplyBump(DifferentialGeometryP *dg, MaskP active) const override
    {
        applyBump(bumpMap_.get(), dg, active);
    }

    static std::shared_ptr<Material> CreateMaterial(const PluginContext &ctx);

  private:
    std::shared_ptr<ColorTexture> Kr_; // sharp conductor reflectance
    std::shared_ptr<ColorTexture> Ks_; // rough conductor reflectance
    std::shared_ptr<FloatTexture> nu_; // u roughness
    std::shared_ptr<FloatTexture> nv_; // v roughness
    // Thin film thickness (nm) and index on the specular lobe.
    std::shared_ptr<FloatTexture> film_;
    std::shared_ptr<FloatTexture> filmindex_;
    // Optional bump/normal map (null = off).
    std::shared_ptr<FloatTexture> bumpMap_;
    // Biased cap on throughput f (0 = off).
    float energyCap_;
};

} // namespace lux2

#endif // LUX2_MATERIAL_SHINYMETAL_H
