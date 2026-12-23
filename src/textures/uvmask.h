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

#ifndef LUX2_TEXTURE_UVMASK_H
#define LUX2_TEXTURE_UVMASK_H

#include "core/texture.h"
#include "core/texture_mapping.h"

#include <memory>

namespace lux2
{
    class PluginContext;

    // Selects between an inner and outer float texture.
    class UVMaskFloatTexture : public FloatTexture
    {
    public:
        UVMaskFloatTexture(const TextureMapping2D &map,
                           std::shared_ptr<Texture<FloatP>> innerTex,
                           std::shared_ptr<Texture<FloatP>> outerTex)
            : m_map(map), m_inner(std::move(innerTex)),
              m_outer(std::move(outerTex))
        {
        }

        FloatP Evaluate(const DifferentialGeometryP &dg,
                        const SpectrumWavelengthsP &sw,
                        MaskP active = MaskP(true)) const override;

        void GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                    FloatP *dv) const override;

        static std::shared_ptr<FloatTexture> CreateFloatTexture(
            const PluginContext &ctx);

    private:
        TextureMapping2D m_map;
        std::shared_ptr<Texture<FloatP>> m_inner;
        std::shared_ptr<Texture<FloatP>> m_outer;
    };

} // namespace lux2

#endif // LUX2_TEXTURE_UVMASK_H
