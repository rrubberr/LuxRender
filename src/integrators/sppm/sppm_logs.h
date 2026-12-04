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

// Worker append helpers packet -> records of a RecordPool.

#ifndef LUX2_INTEGRATORS_SPPM_LOGS_H
#define LUX2_INTEGRATORS_SPPM_LOGS_H

#include "core/math/simd_transpose.h"
#include "core/math/vecp.h"
#include "core/memory/record_pool.h"

#include <enoki/array.h>

#include <algorithm>
#include <cstdint>
#include <limits>

namespace lux2
{
    namespace sppm
    {
        // Lanewise running min/max of positions.
        struct VBox
        {
            FloatP lo[3], hi[3];

            VBox() { Clear(); }
            void Clear()
            {
                const float inf = std::numeric_limits<float>::infinity();
                for (int k = 0; k < 3; ++k)
                {
                    lo[k] = FloatP(inf);
                    hi[k] = FloatP(-inf);
                }
            }
            void Add(const MaskP &m, const FloatP &x, const FloatP &y,
                     const FloatP &z)
            {
                lo[0] = select(m, min(lo[0], x), lo[0]);
                lo[1] = select(m, min(lo[1], y), lo[1]);
                lo[2] = select(m, min(lo[2], z), lo[2]);
                hi[0] = select(m, max(hi[0], x), hi[0]);
                hi[1] = select(m, max(hi[1], y), hi[1]);
                hi[2] = select(m, max(hi[2], z), hi[2]);
            }
            void Reduce(float outLo[3], float outHi[3]) const
            {
                for (int k = 0; k < 3; ++k)
                {
                    outLo[k] = enoki::hmin(lo[k]);
                    outHi[k] = enoki::hmax(hi[k]);
                }
            }
        };

        // Scalar bbox merged from the per worker VBox reductions.
        struct Box
        {
            float lo[3], hi[3];
            Box()
            {
                const float inf = std::numeric_limits<float>::infinity();
                for (int k = 0; k < 3; ++k)
                {
                    lo[k] = inf;
                    hi[k] = -inf;
                }
            }
            void Merge(const float l[3], const float h[3])
            {
                for (int k = 0; k < 3; ++k)
                {
                    lo[k] = std::min(lo[k], l[k]);
                    hi[k] = std::max(hi[k], h[k]);
                }
            }
            bool Valid() const { return lo[0] <= hi[0]; }
        };

        // Append one record per set lane of `m`, reserve consecutive ids,
        // store the transposed register file f[WORDS] into them in one
        // StoreRecords, and the per lane side word.
        template <uint32_t WORDS>
        inline uint32_t AppendRecords(RecordLog &log, RecordPool &pool,
                                      const SimdVec f[], const MaskP &m,
                                      const UInt32P *side = nullptr)
        {
            const unsigned bits = LaneBits(m);
            if (!bits)
                return 0u;
            const uint32_t c = uint32_t(__builtin_popcount(bits));
            const uint32_t first = log.Reserve(c);
            if (first == kNoRecord)
                return 0u;

            alignas(64) uint32_t ids[SimdLanes];
            for (uint32_t l = 0; l < uint32_t(SimdLanes); ++l)
                ids[l] = first; // unmasked lanes: any valid id
            uint32_t k = 0;
            for (unsigned b = bits; b; b &= b - 1u)
                ids[__builtin_ctz(b)] = first + k++;
            StoreRecords<int(WORDS)>(pool.Base(), f, ids, bits);

            if (side)
            {
                alignas(64) uint32_t sv[SimdLanes];
                enoki::store_unaligned(sv, *side);
                uint32_t *sb = pool.SideBase();
                for (unsigned b = bits; b; b &= b - 1u)
                {
                    const unsigned l = unsigned(__builtin_ctz(b));
                    sb[ids[l]] = sv[l];
                }
            }
            return c;
        }

    } // namespace sppm
} // namespace lux2

#endif // LUX2_INTEGRATORS_SPPM_LOGS_H
