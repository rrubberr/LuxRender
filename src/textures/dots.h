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

#ifndef LUX2_TEXTURE_DOTS_H
#define LUX2_TEXTURE_DOTS_H

#include "core/texture.h"
#include "core/texture_mapping.h"

#include <memory>

namespace lux2
{
    class PluginContext;

    // Staggered dot lattice.
    class DotsFloatTexture : public FloatTexture
    {
    public:
        DotsFloatTexture(const TextureMapping2D &map,
                         std::shared_ptr<Texture<FloatP>> insideDot,
                         std::shared_ptr<Texture<FloatP>> outsideDot)
            : m_map(map), m_inside(std::move(insideDot)),
              m_outside(std::move(outsideDot))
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
        std::shared_ptr<Texture<FloatP>> m_inside;
        std::shared_ptr<Texture<FloatP>> m_outside;
    };

} // namespace lux2

#endif // LUX2_TEXTURE_DOTS_H
