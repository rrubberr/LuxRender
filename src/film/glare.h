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

#ifndef LUX2_FILM_GLARE_H
#define LUX2_FILM_GLARE_H

#include "core/film_effect.h"

namespace lux2
{

// Diffraction glare over linear XYZ.
class GlareEffect final : public FilmEffect
{
  public:
    GlareEffect(bool enabled, float amount, float radius, int blades,
                float threshold)
        : enabled_(enabled), amount_(amount), radius_(radius),
          blades_(blades < 1 ? 1 : blades), threshold_(threshold),
          dirty_(enabled)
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
    void SetStringParameterValue(luxComponentParameters param,
                                 const std::string &value) override;
    std::string
    GetStringParameterValue(luxComponentParameters param) const override;

    // Legacy forces a refresh on the final write when glare is enabled.
    void
    ForceUpdate() override
    {
        if (enabled_)
            dirty_ = true;
    }

    static std::unique_ptr<FilmEffect> CreateFilmEffect(const ParamSet &ps);

  private:
    // Rebuild the layer from thresholded src.
    void RebuildLayer(const std::vector<XYZColor> &src,
                      const FilmEffectContext &ctx);
    void RebuildClassic(const std::vector<XYZColor> &src, int w, int h,
                        float absThreshold);
    // Map mode. Returns false when the map images cannot be loaded
    // or the composite is empty (falls back to classic).
    bool RebuildMap(const std::vector<XYZColor> &src, int w, int h,
                    float absThreshold);

    bool enabled_;
    float amount_, radius_;
    int blades_;
    float threshold_;

    // Map mode state.
    bool useMap_ = false;
    std::string pupilFile_, lashesFile_;

    // Cached kernel spectrum K-hat at padded frame size.
    bool kernelValid_ = false;
    std::string kernelPupil_, kernelLashes_;
    int kernelW_ = 0, kernelH_ = 0;
    std::vector<float> kernelRe_, kernelIm_;

    // Persistent layer.
    bool dirty_ = false;
    bool haveLayer_ = false;
    int layerW_ = 0, layerH_ = 0;
    std::vector<XYZColor> layer_;
};

} // namespace lux2

#endif // LUX2_FILM_GLARE_H
