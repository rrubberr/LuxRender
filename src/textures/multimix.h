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

#ifndef LUX2_TEXTURE_MULTIMIX_H
#define LUX2_TEXTURE_MULTIMIX_H

#include "core/texture.h"

#include <memory>
#include <vector>

namespace lux2
{

    class PluginContext;

    // Weighted sum of an arbitrary number of textures.
    class MultiMixTexture : public Texture<FloatP>
    {
    public:
        MultiMixTexture(std::vector<float> weights,
                        std::vector<std::shared_ptr<Texture<FloatP>>> tex)
            : m_weights(std::move(weights)), m_tex(std::move(tex))
        {
        }

        FloatP Evaluate(const DifferentialGeometryP &dg,
                        const SpectrumWavelengthsP &sw,
                        MaskP active = MaskP(true)) const override
        {
            FloatP ret(0.f);
            for (size_t i = 0; i < m_tex.size(); ++i)
                ret += m_weights[i] * m_tex[i]->Evaluate(dg, sw, active);
            return ret;
        }

        void GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                    FloatP *dv) const override
        {
            FloatP dua(0.f), dva(0.f);
            for (size_t i = 0; i < m_tex.size(); ++i)
            {
                FloatP u, v;
                m_tex[i]->GetDuv(dg, &u, &v);
                dua += m_weights[i] * u;
                dva += m_weights[i] * v;
            }
            *du = dua;
            *dv = dva;
        }

        // Constant only when every texture is constant.
        bool IsConstant() const override
        {
            for (const auto &t : m_tex)
                if (!t->IsConstant())
                    return false;
            return true;
        }

        static std::shared_ptr<FloatTexture> CreateFloatTexture(const PluginContext &ctx);
        static std::shared_ptr<ColorTexture> CreateColorTexture(const PluginContext &ctx);

    private:
        std::vector<float> m_weights;
        std::vector<std::shared_ptr<Texture<FloatP>>> m_tex;
    };

} // namespace lux2

#endif // LUX2_TEXTURE_MULTIMIX_H
