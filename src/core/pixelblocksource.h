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

// Block claiming pixel source.

#ifndef LUX2_PIXELBLOCKSOURCE_H
#define LUX2_PIXELBLOCKSOURCE_H

#include "core/film.h"
#include "core/pixelsampler.h"
#include "core/tilequeue.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <functional>
#include <utility>

namespace lux2
{
    // State shared by all workers.
    struct PixelBlockShared
    {
        // Pad so the counter does not share a line with pass constants.
        alignas(128) std::atomic<uint32_t> cursor{0};
        uint32_t totalPixels = 0u;
        // Pixels per claim, overwritten by parameters/callers.
        uint32_t block = 16u;
        uint32_t spp = 1u;
        // The region being rendered.
        Tile full{};
    };

    // One worker's cursor over a PixelBlockShared.
    class PixelBlockSource
    {
    public:
        using StopFn = std::function<bool()>; // halt time / pause / terminate

        // `ps` may be null, in which case pixels are enumerated in scanline order.
        PixelBlockSource(PixelBlockShared &sh, const PixelSampler *ps,
                         Film &film, StopFn stop)
            : m_sh(sh), m_ps(ps), m_film(film), m_stop(std::move(stop))
        {
        }

        // Next whole pixel.
        bool NextPixel(int &x, int &y)
        {
            if (m_pos == m_end)
            {
                if (m_done)
                    return false;
                if (m_stop())
                {
                    m_done = true;
                    return false;
                }
                const uint32_t b =
                    m_sh.cursor.fetch_add(m_sh.block, std::memory_order_relaxed);
                if (b >= m_sh.totalPixels)
                {
                    m_done = true;
                    m_exhausted = true;
                    return false;
                }
                m_pos = b;
                m_end = std::min(m_sh.totalPixels, b + m_sh.block);
                m_claimed += m_end - m_pos;
            }
            GetXY(m_pos++, x, y);
            return true;
        }

        // Publish this worker's samples.
        void Finish()
        {
            if (m_claimed != 0ull)
            {
                m_film.AddSampleCount(double(m_claimed) * double(m_sh.spp));
                m_claimed = 0ull;
            }
        }

        // The counter ran dry so the pass is complete.
        bool Exhausted() const { return m_exhausted; }
        // Stopped before the counter ran dry (pause or halt).
        bool Stopped() const { return m_done && !m_exhausted; }

    private:
        void GetXY(uint32_t pos, int &x, int &y) const
        {
            if (m_ps)
            {
                m_ps->GetPixel(pos, m_sh.full, &x, &y);
                return;
            }
            const uint32_t w = uint32_t(m_sh.full.x1 - m_sh.full.x0);
            x = m_sh.full.x0 + int(pos % w);
            y = m_sh.full.y0 + int(pos / w);
        }

        PixelBlockShared &m_sh;
        const PixelSampler *m_ps;
        Film &m_film;
        StopFn m_stop;
        uint32_t m_pos = 0u, m_end = 0u;
        bool m_done = false, m_exhausted = false;
        uint64_t m_claimed = 0ull;
    };

} // namespace lux2

#endif // LUX2_PIXELBLOCKSOURCE_H
