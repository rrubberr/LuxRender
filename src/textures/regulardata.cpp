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

#include "textures/regulardata.h"

#include "core/dynload.h"
#include "core/error.h"
#include "core/paramset.h"
#include "core/register.h"

namespace lux2
{

    RegularDataTexture::RegularDataTexture(float start, float end,
                                           const float *data, std::size_t n)
        : m_spd(start, end, data, n)
    {
        m_lum = m_spd.Luminance();
    }

    std::shared_ptr<ColorTexture> RegularDataTexture::CreateColorTexture(
        const PluginContext &ctx)
    {
        const ParamSet &p = ctx.Params();
        const float start = p.FindOneFloat("start", 380.f);
        const float end = p.FindOneFloat("end", 720.f);
        std::uint32_t dataCount = 0;
        const float *data = p.FindFloat("data", &dataCount);
        if (dataCount < 2)
        {
            LOG(LUX_ERROR, LUX_MISSINGDATA)
                << "Insufficient data in regulardata texture";
            const float defaultData[] = {1.f, 1.f};
            return std::make_shared<RegularDataTexture>(start, end,
                                                        defaultData, 2);
        }
        return std::make_shared<RegularDataTexture>(start, end, data, dataCount);
    }

    LUX2_REGISTER_COLOR_TEXTURE(RegularDataTexture, "regulardata");

} // namespace lux2
