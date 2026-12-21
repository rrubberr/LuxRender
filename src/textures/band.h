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

#ifndef LUX2_TEXTURE_BAND_H
#define LUX2_TEXTURE_BAND_H

#include "core/texture.h"

#include <memory>
#include <vector>

namespace lux2
{
    class PluginContext;

    // Multisegment blend given ascending `offsets` and one texture per offset.
    class BandTexture : public Texture<FloatP>
    {
    public:
        BandTexture(std::vector<float> offsets,
                    std::vector<std::shared_ptr<Texture<FloatP>>> tex,
                    std::shared_ptr<Texture<FloatP>> amount)
            : m_offsets(std::move(offsets)), m_tex(std::move(tex)),
              m_amount(std::move(amount))
        {
        }

        FloatP Evaluate(const DifferentialGeometryP &dg,
                        const SpectrumWavelengthsP &sw,
                        MaskP active = MaskP(true)) const override;

        void GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                    FloatP *dv) const override;

        bool IsConstant() const override
        {
            for (const auto &t : m_tex)
                if (!t->IsConstant())
                    return false;
            return m_amount->IsConstant();
        }

        static std::shared_ptr<FloatTexture> CreateFloatTexture(
            const PluginContext &ctx);
        static std::shared_ptr<ColorTexture> CreateColorTexture(
            const PluginContext &ctx);

    private:
        // Per lane clamped segment index in [1, n-1] for the given amount.
        Int32P SegmentIndex(const FloatP &a) const;

        std::vector<float> m_offsets;
        std::vector<std::shared_ptr<Texture<FloatP>>> m_tex;
        std::shared_ptr<Texture<FloatP>> m_amount;
    };

} // namespace lux2

#endif // LUX2_TEXTURE_BAND_H
