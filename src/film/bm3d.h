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

#ifndef LUX2_FILM_BM3D_H
#define LUX2_FILM_BM3D_H

#include "core/film_effect.h"

namespace lux2
{

    // BM3D denoise over linear XYZ (Dabov et al. 2007). Must run on the
    // unfiltered pixel means: the pixel reconstruction filter correlates the
    // noise, so this effect uses its own pre filter stage.
    class BM3DEffect final : public FilmEffect
    {
    public:
        BM3DEffect(bool enabled, float strength)
            : m_enabled(enabled), m_strength(strength)
        {
        }

        FilmEffectStage Stage() const override
        {
            return FilmEffectStage::kPreFilterXYZ;
        }

        void ApplyXYZ(std::vector<XYZColor> &xyz,
                      const FilmEffectContext &ctx) override;

        void SetParameterValue(luxComponentParameters param,
                               double value) override;
        bool TryGetParameterValue(luxComponentParameters param,
                                  double &out) const override;

        static std::unique_ptr<FilmEffect> CreateFilmEffect(const ParamSet &ps);

    private:
        bool m_enabled;
        // Multiplier on the estimated noise sigma.
        float m_strength;

        // Last input and output, so that redisplays of an unchanged film
        // (tonemap or response curve edits) do not denoise again.
        std::vector<XYZColor> m_in, m_out;
        int m_cacheW = 0, m_cacheH = 0;
        float m_cacheStrength = 0.f;
    };

} // namespace lux2

#endif // LUX2_FILM_BM3D_H
