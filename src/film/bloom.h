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

#ifndef LUX2_FILM_BLOOM_H
#define LUX2_FILM_BLOOM_H

#include "core/film_effect.h"

namespace lux2
{

    // Approximate bloom over linear XYZ.
    class BloomEffect final : public FilmEffect
    {
    public:
        BloomEffect(bool enabled, float radius, float weight)
            : m_enabled(enabled), m_radius(radius), m_weight(weight)
        {
        }

        FilmEffectStage Stage() const override
        {
            return FilmEffectStage::kPreToneMapXYZ;
        }

        void ApplyXYZ(std::vector<XYZColor> &xyz,
                      const FilmEffectContext &ctx) override;

        void SetParameterValue(luxComponentParameters param,
                               double value) override;
        bool TryGetParameterValue(luxComponentParameters param,
                                  double &out) const override;

        void ForceUpdate() override { m_dirty = true; }

        bool Enabled() const { return m_enabled; }
        float Radius() const { return m_radius; }
        float Weight() const { return m_weight; }

        static std::unique_ptr<FilmEffect> CreateFilmEffect(const ParamSet &ps);

    private:
        bool Active() const
        {
            return m_enabled && m_radius > 0.f && m_weight > 0.f;
        }

        // Separable approximate blur of src into m_layer.
        void RebuildLayer(const std::vector<XYZColor> &src,
                          const FilmEffectContext &ctx);

        bool m_enabled;
        float m_radius, m_weight;

        // Persistent layer.
        bool m_dirty = true;
        bool m_haveLayer = false;
        int m_layerW = 0, m_layerH = 0;
        std::vector<XYZColor> m_layer;
    };

} // namespace lux2

#endif // LUX2_FILM_BLOOM_H
