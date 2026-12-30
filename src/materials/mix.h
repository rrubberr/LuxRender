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

#ifndef LUX2_MATERIAL_MIX_H
#define LUX2_MATERIAL_MIX_H

#include "core/bsdf.h"
#include "core/material.h"
#include "core/texture.h"

#include <memory>

namespace lux2
{

class PluginContext;

// Weighted mix of two named materials.
class MixMaterial : public Material, public BSDF
{
  public:
    MixMaterial(std::shared_ptr<FloatTexture> amount,
                std::shared_ptr<Material> mat1, std::shared_ptr<Material> mat2,
                float energyCap = 0.f)
        : amount_(std::move(amount)), mat1_(std::move(mat1)),
          mat2_(std::move(mat2)), energyCap_(energyCap)
    {
    }

    uint32_t
    flags() const override
    {
        return mat1_->flags() | mat2_->flags();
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

    // Mixture solid angle density: (w1*pdf1 + w2*pdf2).
    FloatP Pdf(const SpectrumWavelengthsP &sw, const Vector3fP &wi,
               const Vector3fP &wo, const DifferentialGeometryP &dg,
               uint32_t typeMask, TransportMode mode,
               MaskP active) const override;

    // Legacy MixBSDF::F = (w1*F1 + w2*F2) / totalWeight.
    void Eval(const SpectrumWavelengthsP &sw, const Vector3fP &wi,
              const Vector3fP &wo, const DifferentialGeometryP &dg,
              TransportMode mode, BSDFEvalP *out, uint32_t typeMask,
              MaskP active) const override;

    // Bump applies the per lane dominant component (w1 >= w2 -> mat1).
    void ApplyBump(DifferentialGeometryP *dg, MaskP active) const override;

    // Resolve to one child per hit only when a child can be null.
    bool
    MayResolve() const override
    {
        constexpr uint32_t kNull = uint32_t(BSDFType::Null);
        return ((mat1_->flags() | mat2_->flags()) & kNull) != 0u;
    }

    // mat1 weight = 1 - amt (same convention as SampleF): amt=1 -> mat2,
    // amt=0 -> mat1. Returns the child's table id.
    UInt32P PickChildID(const DifferentialGeometryP &dg,
                        const SpectrumWavelengthsP &sw, const FloatP &u,
                        MaskP active) const override;

    void
    BindChildren(const MaterialIdMap &ids) override
    {
        id1_ = ids.Find(mat1_.get());
        id2_ = ids.Find(mat2_.get());
    }

    static std::shared_ptr<Material> CreateMaterial(const PluginContext &ctx);

  private:
    std::shared_ptr<FloatTexture> amount_;
    std::shared_ptr<Material> mat1_, mat2_;
    // Children's BsdfPtrTable indices, filled by BindChildren.
    uint32_t id1_ = LUX2_INVALID_MATID, id2_ = LUX2_INVALID_MATID;
    // Biased cap on the combined mixture throughput f (0 = off).
    float energyCap_;
};

} // namespace lux2

#endif // LUX2_MATERIAL_MIX_H
