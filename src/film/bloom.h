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
        : enabled_(enabled), radius_(radius), weight_(weight)
    {
    }

    FilmEffectStage
    Stage() const override
    {
        return FilmEffectStage::kPreToneMapXYZ;
    }

    void ApplyXYZ(std::vector<XYZColor> &xyz,
                  const FilmEffectContext &ctx) override;

    void SetParameterValue(luxComponentParameters param, double value) override;
    bool TryGetParameterValue(luxComponentParameters param,
                              double &out) const override;

    void
    ForceUpdate() override
    {
        dirty_ = true;
    }

    bool
    Enabled() const
    {
        return enabled_;
    }
    float
    Radius() const
    {
        return radius_;
    }
    float
    Weight() const
    {
        return weight_;
    }

    static std::unique_ptr<FilmEffect> CreateFilmEffect(const ParamSet &ps);

  private:
    bool
    Active() const
    {
        return enabled_ && radius_ > 0.f && weight_ > 0.f;
    }

    // Separable approximate blur of src into layer_.
    void RebuildLayer(const std::vector<XYZColor> &src,
                      const FilmEffectContext &ctx);

    bool enabled_;
    float radius_, weight_;

    // Persistent layer.
    bool dirty_ = true;
    bool haveLayer_ = false;
    int layerW_ = 0, layerH_ = 0;
    std::vector<XYZColor> layer_;
};

} // namespace lux2

#endif // LUX2_FILM_BLOOM_H
