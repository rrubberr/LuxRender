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

#ifndef LUX2_FILM_ABERRATION_H
#define LUX2_FILM_ABERRATION_H

#include "core/film_effect.h"

namespace lux2
{

    // Chromatic aberration over display RGB.
    class AberrationEffect final : public FilmEffect
    {
    public:
        AberrationEffect(bool enabled, float amount)
            : m_enabled(enabled), m_amount(amount)
        {
        }

        FilmEffectStage Stage() const override
        {
            return FilmEffectStage::kPostRGB;
        }

        void ApplyRGB(std::vector<RGBColor> &rgb,
                      const FilmEffectContext &ctx) override;

        void SetParameterValue(luxComponentParameters param,
                               double value) override;
        bool TryGetParameterValue(luxComponentParameters param,
                                  double &out) const override;

        bool Enabled() const { return m_enabled; }
        float Amount() const { return m_amount; }

        static std::unique_ptr<FilmEffect> CreateFilmEffect(const ParamSet &ps);

    private:
        bool Active() const
        {
            return m_enabled && m_amount > 0.f;
        }

        bool m_enabled;
        float m_amount;
    };

} // namespace lux2

#endif // LUX2_FILM_ABERRATION_H
