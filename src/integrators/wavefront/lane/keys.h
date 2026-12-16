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

#ifndef LUX2_INTEGRATORS_LANE_KEYS_H
#define LUX2_INTEGRATORS_LANE_KEYS_H

#include "core/math/vecp.h"

#include <algorithm>

namespace lux2
{

    // Upper bound on path depth, for sizing RNG stride.
    constexpr int MAX_DEPTH = 128;

    // RNG dimension namespaces for the `all` strategies.
    constexpr uint32_t NEE_ALL_DIM = 1u << 20;
    constexpr uint32_t LIGHT_ALL_DIM = 1u << 22;

    // Per-bounce, per-light "all" NEE selection dim.
    inline UInt32P NeeAllDim(const Int32P &bounce, uint32_t nT, uint32_t s)
    {
        return UInt32P(NEE_ALL_DIM) +
               (UInt32P(bounce) * UInt32P(nT) + UInt32P(s)) * UInt32P(2u);
    }

    // Connection RNG key for a light subpath slot and vertex counts.
    inline UInt32P ConnKey(const UInt32P &lightSlot, const Int32P &nE,
                           const Int32P &nL)
    {
        constexpr uint32_t S = uint32_t(MAX_DEPTH) + 1u;
        return (lightSlot * UInt32P(S) + UInt32P(nE)) * UInt32P(S) +
               UInt32P(nL);
    }

    // ---------------------------------------------------------------------
    // RNG dimension bases
    // ---------------------------------------------------------------------
    inline int LightOriginBaseI(int eyeDepth)
    {
        return 2 + std::max(0, eyeDepth - 1) * 4;
    }
    inline int NeeBaseI(int loBase, int lightDepth)
    {
        return loBase + 6 + std::max(0, lightDepth - 1) * 4;
    }
    inline UInt32P NeeDim(int neeBase, const Int32P &ei)
    {
        return UInt32P(uint32_t(neeBase)) +
               (UInt32P(ei) - UInt32P(1u)) * UInt32P(4u);
    }
    inline int CamNeeBaseI(int neeBase, int eyeDepth)
    {
        return neeBase + 4 * std::max(0, eyeDepth - 1);
    }
    // First free sequential dim past cam-NEE.
    inline int LensDimBaseI(int eyeDepth, int lightDepth)
    {
        return CamNeeBaseI(NeeBaseI(LightOriginBaseI(eyeDepth), lightDepth),
                           eyeDepth) + 4;
    }

} // namespace lux2

#endif // LUX2_INTEGRATORS_LANE_KEYS_H
