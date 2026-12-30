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

#ifndef LUX2_MATERIAL_GLOSSY_TRANSLUCENT_H
#define LUX2_MATERIAL_GLOSSY_TRANSLUCENT_H

#include "core/material.h"
#include "core/bsdf.h"
#include "core/bsdf_type.h"
#include "core/bump_util.h"
#include "core/texture.h"

#include <memory>

namespace lux2
{

class PluginContext;

// GlossyTranslucent is "glossy_lossy" and a SchlickTranslucentBTDF.

class GlossyTranslucentMaterial : public Material, public BSDF
{
  public:
    GlossyTranslucentMaterial(
        std::shared_ptr<ColorTexture> Kd, std::shared_ptr<ColorTexture> Kt,
        std::shared_ptr<ColorTexture> Ks, std::shared_ptr<ColorTexture> KsBf,
        std::shared_ptr<ColorTexture> Ka, std::shared_ptr<ColorTexture> KaBf,
        std::shared_ptr<FloatTexture> index,
        std::shared_ptr<FloatTexture> indexBf,
        std::shared_ptr<FloatTexture> depth,
        std::shared_ptr<FloatTexture> depthBf, std::shared_ptr<FloatTexture> nu,
        std::shared_ptr<FloatTexture> nuBf, std::shared_ptr<FloatTexture> nv,
        std::shared_ptr<FloatTexture> nvBf, bool multibounce,
        bool multibounceBf, std::shared_ptr<FloatTexture> bumpMap = nullptr,
        float energyCap = 0.f)
        : Kd_(std::move(Kd)), Kt_(std::move(Kt)), Ks_(std::move(Ks)),
          KsBf_(std::move(KsBf)), Ka_(std::move(Ka)), KaBf_(std::move(KaBf)),
          index_(std::move(index)), indexBf_(std::move(indexBf)),
          depth_(std::move(depth)), depthBf_(std::move(depthBf)),
          nu_(std::move(nu)), nuBf_(std::move(nuBf)), nv_(std::move(nv)),
          nvBf_(std::move(nvBf)), multibounce_(multibounce),
          multibounceBf_(multibounceBf), bumpMap_(std::move(bumpMap)),
          energyCap_(energyCap)
    {
    }

    uint32_t
    flags() const override
    {
        return uint32_t(BSDFType::GlossyReflection)
               | uint32_t(BSDFType::DiffuseTransmission)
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

    FloatP Pdf(const SpectrumWavelengthsP &sw, const Vector3fP &wi,
               const Vector3fP &wo, const DifferentialGeometryP &dg,
               uint32_t typeMask, TransportMode, MaskP active) const override;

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
    std::shared_ptr<ColorTexture> Kd_, Kt_, Ks_, KsBf_, Ka_, KaBf_;
    std::shared_ptr<FloatTexture> index_, indexBf_, depth_, depthBf_;
    std::shared_ptr<FloatTexture> nu_, nuBf_, nv_, nvBf_;
    bool multibounce_, multibounceBf_;
    std::shared_ptr<FloatTexture> bumpMap_;
    // Biased cap on throughput f (0 = off).
    float energyCap_;
};

} // namespace lux2

#endif // LUX2_MATERIAL_GLOSSY_TRANSLUCENT_H
