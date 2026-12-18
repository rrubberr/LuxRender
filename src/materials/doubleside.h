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

 #ifndef LUX2_MATERIAL_DOUBLESIDE_H
#define LUX2_MATERIAL_DOUBLESIDE_H

#include "core/bsdf.h"
#include "core/material.h"

#include <memory>

namespace lux2
{

    class PluginContext;

    // Front/back side dispatch over two named materials. A wrapper only: all
    // BSDF math lives in the sub-materials. Mirrors legacy DoubleSideBSDF,
    // which routes every call on Dot(wo, ng) against the true geometric normal.
    class DoubleSideMaterial : public Material, public BSDF
    {
    public:
        DoubleSideMaterial(std::shared_ptr<Material> frontMat,
                           std::shared_ptr<Material> backMat,
                           bool useFrontForFront, bool useFrontForBack)
            : m_frontMat(std::move(frontMat)), m_backMat(std::move(backMat)),
              m_useFrontForFront(useFrontForFront),
              m_useFrontForBack(useFrontForBack)
        {
        }

        uint32_t flags() const override
        {
            return m_frontMat->flags() | m_backMat->flags();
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
                   uint32_t typeMask, TransportMode mode,
                   MaskP active) const override;

        void Eval(const SpectrumWavelengthsP &sw, const Vector3fP &wi,
                  const Vector3fP &wo, const DifferentialGeometryP &dg,
                  TransportMode mode, BSDFEvalP *out,
                  uint32_t typeMask, MaskP active) const override;

        // Forward bump to the side's submaterial. dg.entering == legacy
        // Dot(wo, ng) > 0 (entering = dot(rayD, ng) < 0, wo = -rayD).
        void ApplyBump(DifferentialGeometryP *dg, MaskP active) const override;

        static std::shared_ptr<Material> CreateMaterial(const PluginContext &ctx);

    private:
        std::shared_ptr<Material> m_frontMat, m_backMat;
        bool m_useFrontForFront, m_useFrontForBack;
    };

} // namespace lux2

#endif // LUX2_MATERIAL_DOUBLESIDE_H