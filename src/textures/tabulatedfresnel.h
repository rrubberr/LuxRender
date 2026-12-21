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

#ifndef LUX2_TEXTURE_TABULATEDFRESNEL_H
#define LUX2_TEXTURE_TABULATEDFRESNEL_H

#include "core/color/spd_table.h"
#include "core/texture.h"

#include <memory>
#include <vector>

namespace lux2
{

    class PluginContext;

    // A complex IOR (n, k) tabulated at irregular wavelengths.
    class TabulatedFresnel : public FresnelTexture
    {
    public:
        // wl/n/k must be increasing in wavelength with n >= 2 entries.
        TabulatedFresnel(const std::vector<float> &wl,
                         const std::vector<float> &n,
                         const std::vector<float> &k);

        FresnelGeneralP Evaluate(const DifferentialGeometryP &dg,
                                 const SpectrumWavelengthsP &sw,
                                 MaskP active = MaskP(true)) const override
        {
            FresnelGeneralP f;
            f.eta = m_n.SampleP(sw.w);
            f.k = m_k.SampleP(sw.w);
            // Legacy AUTO_FRESNEL with k > 0 resolves to Conductor.
            f.model = FresnelModel::Full;
            return f;
        }

        bool IsConstant() const override { return true; }

    private:
        RegularSPDTable m_n;
        RegularSPDTable m_k;
    };

    // Plugins resolving a complex IOR table from a file or preset.
    class SopraTexture
    {
    public:
        static std::shared_ptr<FresnelTexture> CreateFresnelTexture(
            const PluginContext &ctx);
    };

    class LuxpopTexture
    {
    public:
        static std::shared_ptr<FresnelTexture> CreateFresnelTexture(
            const PluginContext &ctx);
    };

    class FresnelPreset
    {
    public:
        static std::shared_ptr<FresnelTexture> CreateFresnelTexture(
            const PluginContext &ctx);
    };

    // Dispatches sopra -> luxpop -> preset.
    class FresnelName
    {
    public:
        static std::shared_ptr<FresnelTexture> CreateFresnelTexture(
            const PluginContext &ctx);
    };

} // namespace lux2

#endif // LUX2_TEXTURE_TABULATEDFRESNEL_H
