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

#ifndef LUX2_FILM_EFFECT_H
#define LUX2_FILM_EFFECT_H

#include "core/api.h"
#include "core/color/spectrum.h"

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace lux2
{
    class ParamSet;

    // Where an effect sits in the display pipeline.
    enum class FilmEffectStage
    {
        kPreFilterXYZ,  // linear XYZ pixel means, before filter convolution
        kPreToneMapXYZ, // linear XYZ, after filter convolution
        kPostRGB        // display RGB, after tonemap/camera response
    };

    // Frame geometry for display build.
    struct FilmEffectContext
    {
        int xRes, yRes;     // full frame in pixels
        int xStart, yStart; // crop origin in full frame pixels
        int xCount, yCount; // buffer dimensions
    };

    // A post processing effect applied on top of the rendered image.
    class FilmEffect
    {
    public:
        virtual ~FilmEffect() = default;

        virtual FilmEffectStage Stage() const = 0;

        // Transforms where at most one matches Stage().
        virtual void ApplyXYZ(std::vector<XYZColor> &,
                              const FilmEffectContext &)
        {
        }
        virtual void ApplyRGB(std::vector<RGBColor> &,
                              const FilmEffectContext &)
        {
        }

        // Runtime parameter updates.
        virtual void SetParameterValue(luxComponentParameters, double) {}

        // Runtime parameter queries.
        virtual bool TryGetParameterValue(luxComponentParameters,
                                          double &) const
        {
            return false;
        }

        // String parameters (pupil/lashes map filenames).
        virtual void SetStringParameterValue(luxComponentParameters,
                                             const std::string &)
        {
        }
        virtual std::string GetStringParameterValue(
            luxComponentParameters) const
        {
            return std::string();
        }

        // Force a layer refresh before the last write.
        virtual void ForceUpdate() {}
    };

    // Registry.
    typedef std::unique_ptr<FilmEffect> (*CreateFilmEffect)(const ParamSet &);
    std::map<std::string, CreateFilmEffect> &RegisteredFilmEffects();
    std::unique_ptr<FilmEffect> MakeFilmEffect(const std::string &name,
                                               const ParamSet &ps);

    template <class T>
    struct RegisterFilmEffectLoader
    {
        RegisterFilmEffectLoader(const std::string &name, CreateFilmEffect fn)
        {
            RegisteredFilmEffects()[name] = fn;
        }
    };

} // namespace lux2

#define LUX2_REGISTER_FILM_EFFECT(T, name)                             \
    static ::lux2::RegisterFilmEffectLoader<T> __attribute__((used))   \
        r_lux2_filmeffect_##T(name, &T::CreateFilmEffect)

#endif // LUX2_FILM_EFFECT_H
