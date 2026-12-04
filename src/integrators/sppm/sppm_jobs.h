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

// Job sources for the persistent-worker regions.
//    TileJobCursor: eye pixels.
//    BlockCursor:   photon indices.

#ifndef LUX2_INTEGRATORS_SPPM_JOBS_H
#define LUX2_INTEGRATORS_SPPM_JOBS_H

#include "core/parallel/parallel_util.h"
#include "integrators/wavefront/lane/jobs.h"

#include <algorithm>
#include <cstdint>

namespace lux2
{
    namespace sppm
    {
        // Geometry of the tile grid over the crop window.
        struct TileGrid
        {
            int xStart = 0, yStart = 0; // film coordinates of the crop origin
            int w = 0, h = 0;           // crop size
            int tile = 32;
            int nx() const { return (w + tile - 1) / tile; }
            int ny() const { return (h + tile - 1) / tile; }
            uint64_t Count() const { return uint64_t(nx()) * uint64_t(ny()); }
            // Tile t in film coordinates clamped to the crop extent.
            void Get(uint64_t t, int *x0, int *y0, int *x1, int *y1) const
            {
                const int tx = int(t % uint64_t(nx()));
                const int ty = int(t / uint64_t(nx()));
                *x0 = xStart + tx * tile;
                *y0 = yStart + ty * tile;
                *x1 = std::min(*x0 + tile, xStart + w);
                *y1 = std::min(*y0 + tile, yStart + h);
            }
        };

        // PS is a PixelSampler; null means scanline order.
        template <class PS>
        class TileJobCursorT
        {
        public:
            TileJobCursorT(const TileGrid &g, ClaimCounter &ctr, const PS *ps)
                : m_g(g), m_ctr(ctr), m_ps(ps), m_nTiles(g.Count())
            {
            }

            bool Next(Job &j)
            {
                for (;;)
                {
                    if (m_pos < m_total)
                    {
                        int x, y;
                        if (m_ps)
                            m_ps->GetPixel(m_pos, m_tile, &x, &y);
                        else
                        {
                            const uint32_t tw =
                                uint32_t(m_tile.x1 - m_tile.x0);
                            x = m_tile.x0 + int(m_pos % tw);
                            y = m_tile.y0 + int(m_pos / tw);
                        }
                        j = Job{x, y, 0u};
                        ++m_pos;
                        return true;
                    }
                    if (m_done)
                        return false;
                    const uint64_t t = m_ctr.Claim(1);
                    if (t >= m_nTiles)
                    {
                        m_done = true;
                        return false;
                    }
                    m_g.Get(t, &m_tile.x0, &m_tile.y0, &m_tile.x1,
                            &m_tile.y1);
                    m_pos = 0;
                    m_total = m_ps ? uint32_t(m_ps->TotalPixels(m_tile))
                                   : uint32_t(m_tile.x1 - m_tile.x0) *
                                         uint32_t(m_tile.y1 - m_tile.y0);
                }
            }

        private:
            TileGrid m_g;
            ClaimCounter &m_ctr;
            const PS *m_ps;
            uint64_t m_nTiles;
            Tile m_tile{};
            uint32_t m_pos = 0, m_total = 0;
            bool m_done = false;
        };

        // Photon indices [begin, end) handed out `claim` at a time.
        class BlockCursor
        {
        public:
            BlockCursor(uint32_t begin, uint32_t end, uint32_t claim,
                        ClaimCounter &ctr)
                : m_begin(begin), m_end(end), m_claim(claim), m_ctr(ctr)
            {
            }
            // False once the global range is dry.
            bool Next(uint32_t *idx)
            {
                if (m_cur == m_curEnd)
                {
                    if (m_done)
                        return false;
                    const uint64_t off = m_ctr.Claim(m_claim);
                    if (m_begin + off >= m_end)
                    {
                        m_done = true;
                        return false;
                    }
                    m_cur = uint32_t(m_begin + off);
                    m_curEnd = uint32_t(
                        std::min<uint64_t>(m_end, uint64_t(m_cur) + m_claim));
                }
                *idx = m_cur++;
                return true;
            }
            bool Done() const { return m_done && m_cur == m_curEnd; }

        private:
            uint32_t m_begin, m_end, m_claim;
            ClaimCounter &m_ctr;
            uint32_t m_cur = 0, m_curEnd = 0;
            bool m_done = false;
        };

    } // namespace sppm
} // namespace lux2

#endif // LUX2_INTEGRATORS_SPPM_JOBS_H
