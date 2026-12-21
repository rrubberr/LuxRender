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

#ifndef LUX2_TEXTURE_EQUALENERGY_H
#define LUX2_TEXTURE_EQUALENERGY_H

#include "core/texture.h"
#include "core/color/spd_table.h"

#include <memory>

namespace lux2
{

    class PluginContext;

    // A flat spectral power distribution.
    class EqualEnergyTexture : public ColorTexture
    {
    public:
        explicit EqualEnergyTexture(float energy);

        SWCSpectrumP Evaluate(const DifferentialGeometryP &,
                              const SpectrumWavelengthsP &,
                              MaskP = MaskP(true)) const override
        {
            return m_value;
        }

        bool IsConstant() const override { return true; }

        // Legacy Y() == EqualSPD(e).Y().
        std::optional<float> IntegratedLuminance() const override
        {
            return m_lum;
        }

        static std::shared_ptr<ColorTexture> CreateColorTexture(const PluginContext &ctx);

    private:
        float m_energy;
        FloatP m_value;
        float m_lum;
    };

} // namespace lux2

#endif // LUX2_TEXTURE_EQUALENERGY_H
