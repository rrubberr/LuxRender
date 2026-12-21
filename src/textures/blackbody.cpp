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

#include "textures/blackbody.h"

#include "core/color/color.h"
#include "core/dynload.h"
#include "core/paramset.h"
#include "core/register.h"

namespace lux2
{

    BlackBodyTexture::BlackBodyTexture(float tempK)
    {
        // Fill the Planck curve, normalize to peak, clamp (legacy
        // BlackbodySPD::init).
        float samples[BLACKBODY_SAMPLES];
        BuildBlackbodySPD(tempK, samples);

        m_spd = RegularSPDTable(WAVELENGTH_START, WAVELENGTH_END, samples,
                                BLACKBODY_SAMPLES);
        m_lum = m_spd.Luminance();
    }

    std::shared_ptr<ColorTexture> BlackBodyTexture::CreateColorTexture(
        const PluginContext &ctx)
    {
        return std::make_shared<BlackBodyTexture>(
            ctx.Params().FindOneFloat("temperature", 6500.f));
    }

    LUX2_REGISTER_COLOR_TEXTURE(BlackBodyTexture, "blackbody");

} // namespace lux2
