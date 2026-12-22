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

#include "materials/metal.h"

#include "core/dynload.h"
#include "core/material_util.h"
#include "core/register.h"
#include "materials/metal2.h"
#include "textures/tabulatedfresnel.h"

#include <memory>
#include <string>

namespace lux2
{

    namespace
    {
        // Legacy metal resolves (n, k) from a metal name or HnK data file.
        class ConductorFresnel : public FresnelTexture
        {
        public:
            explicit ConductorFresnel(std::shared_ptr<FresnelTexture> inner)
                : m_inner(std::move(inner))
            {
            }

            FresnelGeneralP Evaluate(const DifferentialGeometryP &dg,
                                     const SpectrumWavelengthsP &sw,
                                     MaskP active = MaskP(true)) const override
            {
                FresnelGeneralP f = m_inner->Evaluate(dg, sw, active);
                // Legacy FresnelConductor FrCond(|cosThetaH|).
                f.model = FresnelModel::Conductor;
                return f;
            }

            bool IsConstant() const override { return m_inner->IsConstant(); }

        private:
            std::shared_ptr<FresnelTexture> m_inner;
        };
    } // namespace

    std::shared_ptr<Material> MetalMaterial::CreateMaterial(
        const PluginContext &ctx)
    {
        // Resolve n/k from "filename" then sopra -> luxpop -> preset.
        std::shared_ptr<FresnelTexture> fr =
            FresnelName::CreateFresnelTexture(ctx);
        if (!fr)
            return nullptr;

        auto conductor = std::make_shared<ConductorFresnel>(std::move(fr));
        auto nu = getFloatTex(ctx, "uroughness", 0.1f);
        auto nv = getFloatTex(ctx, "vroughness", 0.1f);
        auto bumpMap = getBumpTex(ctx);
        // Biased per bounce throughput cap (0 = off).
        const float energyCap = ctx.Params().FindOneFloat("energycap", 0.f);

        return std::make_shared<Metal2Material>(std::move(conductor),
                                                std::move(nu), std::move(nv),
                                                std::move(bumpMap), energyCap);
    }

    LUX2_REGISTER_MATERIAL(MetalMaterial, "metal");

} // namespace lux2
