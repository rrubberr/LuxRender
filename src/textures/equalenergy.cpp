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

#include "textures/equalenergy.h"

#include "core/dynload.h"
#include "core/paramset.h"
#include "core/register.h"

namespace lux2
{

    EqualEnergyTexture::EqualEnergyTexture(float energy)
        : m_energy(energy), m_value(FloatP(energy))
    {
        // Legacy Y() == EqualSPD(e).Y() is a flat 2 sample table over [380,720].
        const float flat[2] = {energy, energy};
        RegularSPDTable spd(WAVELENGTH_START, WAVELENGTH_END, flat, 2);
        m_lum = spd.Luminance();
    }

    std::shared_ptr<ColorTexture> EqualEnergyTexture::CreateColorTexture(
        const PluginContext &ctx)
    {
        return std::make_shared<EqualEnergyTexture>(
            ctx.Params().FindOneFloat("energy", 1.f));
    }

    LUX2_REGISTER_COLOR_TEXTURE(EqualEnergyTexture, "equalenergy");

} // namespace lux2
