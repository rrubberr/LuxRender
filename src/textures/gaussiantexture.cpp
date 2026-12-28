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

#include "textures/gaussiantexture.h"

#include "core/dynload.h"
#include "core/math/math.h"
#include "core/paramset.h"
#include "core/register.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace lux2
{
    namespace
    {
        // Legacy GAUSS_CACHE_* constants.
        constexpr float GAUSS_CACHE_START = 380.f;
        constexpr float GAUSS_CACHE_END = 720.f;
        constexpr int GAUSS_CACHE_SAMPLES = 512;
    } // namespace

    GaussianTexture::GaussianTexture(float mean, float width, float refl)
    {
        // Guard a degenerate width so scale2 stays finite.
        const float w = std::max(width, EPS_DENOM);
        const float scale2 = -0.5f / (w * w);

        // Fill the cache with the Gaussian curve, then clamp to >= 0.
        std::vector<float> samples(GAUSS_CACHE_SAMPLES);
        for (int i = 0; i < GAUSS_CACHE_SAMPLES; ++i)
        {
            const float wl = GAUSS_CACHE_START +
                             ((GAUSS_CACHE_END - GAUSS_CACHE_START) /
                              float(GAUSS_CACHE_SAMPLES - 1)) *
                                 float(i);
            const float x = wl - mean;
            samples[i] = std::max(0.f, refl * std::exp(x * x * scale2));
        }
        m_spd = RegularSPDTable(GAUSS_CACHE_START, GAUSS_CACHE_END,
                                samples.data(), samples.size());
        m_lum = m_spd.Luminance();
    }

    std::shared_ptr<ColorTexture> GaussianTexture::CreateColorTexture(
        const PluginContext &ctx)
    {
        const ParamSet &p = ctx.Params();
        return std::make_shared<GaussianTexture>(
            p.FindOneFloat("wavelength", 550.f),
            p.FindOneFloat("width", 50.f), p.FindOneFloat("energy", 1.f));
    }

    LUX2_REGISTER_COLOR_TEXTURE(GaussianTexture, "gaussian");

} // namespace lux2
