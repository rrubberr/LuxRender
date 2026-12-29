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

#include "textures/irregulardata.h"

#include "core/dynload.h"
#include "core/error.h"
#include "core/paramset.h"
#include "core/register.h"

#include <cmath>

namespace lux2
{

IrregularDataTexture::IrregularDataTexture(const float *wl, const float *data,
                                           std::size_t n, float resolution)
{
    // Linear resampling onto a regular grid.
    const float lambdaMin = wl[0];
    const float lambdaMax = wl[n - 1];
    const std::size_t sn = static_cast<std::size_t>(
                               std::ceil((lambdaMax - lambdaMin) / resolution))
                           + 1;

    std::vector<float> sam(sn);
    std::size_t k = 0;
    for (std::size_t i = 0; i < sn; ++i)
        {
            const float lambda = lambdaMin + float(i) * resolution;
            if (lambda < wl[0] || lambda > wl[n - 1])
                {
                    sam[i] = 0.f;
                    continue;
                }
            for (; k < n; ++k)
                if (wl[k] >= lambda)
                    break;
            if (wl[k] == lambda)
                {
                    sam[i] = data[k];
                }
            else
                {
                    const float intervalWidth = wl[k] - wl[k - 1];
                    const float u = (lambda - wl[k - 1]) / intervalWidth;
                    sam[i] = data[k - 1] + u * (data[k] - data[k - 1]);
                }
        }

    m_spd = RegularSPDTable(lambdaMin, lambdaMax, sam.data(), sn);
    m_lum = m_spd.Luminance();
}

std::shared_ptr<ColorTexture>
IrregularDataTexture::CreateColorTexture(const PluginContext &ctx)
{
    const ParamSet &p = ctx.Params();
    std::uint32_t wlCount = 0;
    const float *wl = p.FindFloat("wavelengths", &wlCount);
    std::uint32_t dataCount = 0;
    const float *data = p.FindFloat("data", &dataCount);
    if (wlCount != dataCount)
        {
            LOG(LUX_ERROR, LUX_BADTOKEN)
                << "Number of wavelengths '" << wlCount
                << "' does not match number of data values '" << dataCount
                << "' in irregulardata texture definition.";
            wlCount = dataCount = 0;
        }
    if (dataCount < 2 || wlCount < 2)
        {
            LOG(LUX_ERROR, LUX_MISSINGDATA)
                << "Insufficient data in irregulardata texture";
            const float defaultWl[] = { 380.f, 720.f };
            const float defaultData[] = { 1.f, 1.f };
            return std::make_shared<IrregularDataTexture>(defaultWl,
                                                          defaultData, 2);
        }
    return std::make_shared<IrregularDataTexture>(wl, data, dataCount);
}

LUX2_REGISTER_COLOR_TEXTURE(IrregularDataTexture, "irregulardata");

} // namespace lux2
