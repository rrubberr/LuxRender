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

#ifndef LUX2_TEXTURE_BRICK_H
#define LUX2_TEXTURE_BRICK_H

#include "core/texture.h"
#include "core/texture_mapping.h"

#include <memory>
#include <string>

namespace lux2
{
    class PluginContext;

    enum class MasonryBond : std::uint8_t
    {
        Flemish,
        Running,
        English,
        Herringbone,
        Basket,
        Ketting
    };

    // Shared mapping, dimensions, bond geometry.
    class BrickCore
    {
    public:
        BrickCore(const TextureMapping3D &map,
                  std::shared_ptr<Texture<FloatP>> tex1,
                  std::shared_ptr<Texture<FloatP>> tex2,
                  std::shared_ptr<Texture<FloatP>> tex3,
                  float brickWidth, float brickHeight, float brickDepth,
                  float mortarSize, float run, MasonryBond bond,
                  float offX = 0.f, float offY = 0.f, float offZ = 0.f);

    protected:
        // Evaluate the bond pattern.
        struct BondResult
        {
            MaskP isBrick;
            Point3fP brickIndex;
        };
        BondResult EvalBond(const Point3fP &P) const;

        TextureMapping3D m_map;
        std::shared_ptr<Texture<FloatP>> m_tex1; // brick
        std::shared_ptr<Texture<FloatP>> m_tex2; // mortar
        std::shared_ptr<Texture<FloatP>> m_tex3; // modulation
        float m_brickWidth, m_brickHeight, m_brickDepth;
        float m_mortarSize;
        float m_run;
        MasonryBond m_bond;
        // Normalized mortar/bevel widths.
        float m_mortarW, m_mortarH, m_mortarD;
        // Offset applied after normalization.
        float m_offX, m_offY, m_offZ;
        // Herringbone/Basket proportion.
        float m_proportion, m_invProportion;
    };

    class BrickFloatTexture : public FloatTexture, public BrickCore
    {
    public:
        using BrickCore::BrickCore;

        FloatP Evaluate(const DifferentialGeometryP &dg,
                        const SpectrumWavelengthsP &sw,
                        MaskP active = MaskP(true)) const override;

        void GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                    FloatP *dv) const override;

        static std::shared_ptr<FloatTexture> CreateFloatTexture(
            const PluginContext &ctx);
    };

    class BrickColorTexture : public ColorTexture, public BrickCore
    {
    public:
        using BrickCore::BrickCore;

        SWCSpectrumP Evaluate(const DifferentialGeometryP &dg,
                              const SpectrumWavelengthsP &sw,
                              MaskP active = MaskP(true)) const override;

        void GetDuv(const DifferentialGeometryP &dg, FloatP *du,
                    FloatP *dv) const override;

        static std::shared_ptr<ColorTexture> CreateColorTexture(
            const PluginContext &ctx);
    };

} // namespace lux2

#endif // LUX2_TEXTURE_BRICK_H
