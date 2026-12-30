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
    Glossy2Material(
        std::shared_ptr<ColorTexture> Kd, std::shared_ptr<ColorTexture> Ks,
        std::shared_ptr<ColorTexture> Ka, std::shared_ptr<FloatTexture> index,
        std::shared_ptr<FloatTexture> depth, std::shared_ptr<FloatTexture> nu,
        std::shared_ptr<FloatTexture> nv, std::shared_ptr<FloatTexture> sigma,
        bool multibounce, std::shared_ptr<FloatTexture> bumpMap = nullptr,
        float energyCap = 0.f)
        : Kd_(std::move(Kd)), Ks_(std::move(Ks)), Ka_(std::move(Ka)),
          index_(std::move(index)), depth_(std::move(depth)),
          nu_(std::move(nu)), nv_(std::move(nv)), sigma_(std::move(sigma)),
          multibounce_(multibounce), bumpMap_(std::move(bumpMap)),
          energyCap_(energyCap)
    {
    }

    uint32_t
    flags() const override
    {
        return uint32_t(BSDFType::DiffuseReflection)
               | uint32_t(BSDFType::GlossyReflection)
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

    // Mixture solid angle density: wBase * diffuse + wCoating * Schlick.
    FloatP Pdf(const SpectrumWavelengthsP &sw, const Vector3fP &wi,
               const Vector3fP &wo, const DifferentialGeometryP &dg, uint32_t,
               TransportMode, MaskP active) const override;

    // Legacy SchlickBSDF::F is non-empty (coating + filtered base), so
    // glossy contributes to NEE. f carries |cos(light)|.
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
    std::shared_ptr<ColorTexture> Kd_;
    std::shared_ptr<ColorTexture> Ks_;
    std::shared_ptr<ColorTexture> Ka_;
    std::shared_ptr<FloatTexture> index_;
    std::shared_ptr<FloatTexture> depth_;
    std::shared_ptr<FloatTexture> nu_;
    std::shared_ptr<FloatTexture> nv_;
    std::shared_ptr<FloatTexture> sigma_;
    bool multibounce_;
    std::shared_ptr<FloatTexture> bumpMap_;
    // Biased cap on throughput f (0 = off).
    float energyCap_;
};

} // namespace lux2

#endif // LUX2_MATERIAL_GLOSSY2_H
