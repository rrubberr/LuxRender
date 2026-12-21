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

#ifndef LUX2_TEXTURE_SUBTRACT_H
#define LUX2_TEXTURE_SUBTRACT_H

#include "core/texture.h"

#include <memory>

namespace lux2
{
    class PluginContext;

    // tex1 - tex2 "subtract" texture.
    class SubtractTexture : public Texture<FloatP>
    {
    public:
        SubtractTexture(std::shared_ptr<Texture<FloatP>> t1,
                        std::shared_ptr<Texture<FloatP>> t2)
            : m_t1(std::move(t1)), m_t2(std::move(t2))
        {
        }

        FloatP Evaluate(const DifferentialGeometryP &dg,
                        const SpectrumWavelengthsP &sw,
                        MaskP active = MaskP(true)) const override
        {
            return m_t1->Evaluate(dg, sw, active) -
                   m_t2->Evaluate(dg, sw, active);
        }

        void GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                    FloatP *dv) const override
        {
            FloatP du1, dv1, du2, dv2;
            m_t1->GetDuv(dg, &du1, &dv1);
            m_t2->GetDuv(dg, &du2, &dv2);
            *du = du1 - du2;
            *dv = dv1 - dv2;
        }

        bool IsConstant() const override
        {
            return m_t1->IsConstant() && m_t2->IsConstant();
        }

        static std::shared_ptr<FloatTexture> CreateFloatTexture(
            const PluginContext &ctx);
        static std::shared_ptr<ColorTexture> CreateColorTexture(
            const PluginContext &ctx);

    private:
        std::shared_ptr<Texture<FloatP>> m_t1;
        std::shared_ptr<Texture<FloatP>> m_t2;
    };

} // namespace lux2

#endif // LUX2_TEXTURE_SUBTRACT_H
