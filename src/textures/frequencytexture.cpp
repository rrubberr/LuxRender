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

#include "textures/frequencytexture.h"

#include "core/dynload.h"
#include "core/paramset.h"
#include "core/register.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace lux2
{
    namespace
    {
        // Legacy FREQ_CACHE_* constants.
        constexpr float FREQ_CACHE_START = 380.f;
        constexpr float FREQ_CACHE_END = 720.f;
        constexpr int FREQ_CACHE_SAMPLES = 2048;
    } // namespace

    FrequencyTexture::FrequencyTexture(float freq, float phase, float refl)
    {
        // Fill the cache with the legacy sine curve, then clamp to >= 0
        // (which matters when refl < 0).
        std::vector<float> samples(FREQ_CACHE_SAMPLES);
        for (int i = 0; i < FREQ_CACHE_SAMPLES; ++i)
        {
            const float w = FREQ_CACHE_START +
                            ((FREQ_CACHE_END - FREQ_CACHE_START) /
                             float(FREQ_CACHE_SAMPLES - 1)) *
                                float(i);
            samples[i] =
                std::max(0.f, (std::sin(w * freq + phase) + 1.0f) * 0.5f * refl);
        }
        m_spd = RegularSPDTable(FREQ_CACHE_START, FREQ_CACHE_END,
                                samples.data(), samples.size());
        m_lum = m_spd.Luminance();
    }

    std::shared_ptr<ColorTexture> FrequencyTexture::CreateColorTexture(
        const PluginContext &ctx)
    {
        const ParamSet &p = ctx.Params();
        return std::make_shared<FrequencyTexture>(
            p.FindOneFloat("freq", .03f), p.FindOneFloat("phase", .5f),
            p.FindOneFloat("energy", 1.f));
    }

    LUX2_REGISTER_COLOR_TEXTURE(FrequencyTexture, "frequency");

} // namespace lux2
