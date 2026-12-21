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

#include "core/color/spd_table.h"
#include "core/color/data/xyzbasis.h"

#include <enoki/array.h>

namespace lux2
{

    FloatP RegularSPDTable::SampleP(const FloatP &lambda) const
    {
        const int n = static_cast<int>(m_samples.size());
        if (n <= 1)
            return FloatP(0.f);

        // x in [0, n-1] for in range wavelengths.
        const FloatP x = (lambda - FloatP(m_min)) * FloatP(m_invDelta);
        const Int32P b0f = enoki::floor2int<Int32P>(x);
        // Clamp gather indices to the table.
        const Int32P b0 = clamp(b0f, Int32P(0), Int32P(n - 1));
        const Int32P b1 = min(b0 + 1, Int32P(n - 1));
        const FloatP lo = gather<FloatP>(m_samples.data(), b0);
        const FloatP hi = gather<FloatP>(m_samples.data(), b1);
        const FloatP dx = x - FloatP(b0);
        const FloatP v = lo + dx * (hi - lo);

        // OOB wavelengths sample to zero.
        const MaskP inRange = (lambda >= FloatP(m_min)) & (lambda <= FloatP(m_max));
        return enoki::select(inRange, v, FloatP(0.f));
    }

    float RegularSPDTable::Luminance() const
    {
        // SPD::Y(): sum over the CIE grid of Sample(lambda) * CIE_Y, scaled by 683.
        float y = 0.f;
        for (unsigned int i = 0; i < nCIE; ++i)
            y += Sample(float(CIEstart + i)) * CIE_Y[i];
        return y * 683.f;
    }

} // namespace lux2
