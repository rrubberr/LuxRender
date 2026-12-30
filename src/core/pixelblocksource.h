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
    alignas(128) std::atomic<uint32_t> cursor{ 0 };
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
    PixelBlockSource(PixelBlockShared &sh, const PixelSampler *ps, Film &film,
                     StopFn stop)
        : sh_(sh), ps_(ps), film_(film), stop_(std::move(stop))
    {
    }

    // Next whole pixel.
    bool
    NextPixel(int &x, int &y)
    {
        if (pos_ == end_)
            {
                if (done_)
                    return false;
                if (stop_())
                    {
                        done_ = true;
                        return false;
                    }
                const uint32_t b = sh_.cursor.fetch_add(
                    sh_.block, std::memory_order_relaxed);
                if (b >= sh_.totalPixels)
                    {
                        done_ = true;
                        exhausted_ = true;
                        return false;
                    }
                pos_ = b;
                end_ = std::min(sh_.totalPixels, b + sh_.block);
                claimed_ += end_ - pos_;
            }
        GetXY(pos_++, x, y);
        return true;
    }

    // Publish this worker's samples.
    void
    Finish()
    {
        if (claimed_ != 0ull)
            {
                film_.AddSampleCount(double(claimed_) * double(sh_.spp));
                claimed_ = 0ull;
            }
    }

    // The counter ran dry so the pass is complete.
    bool
    Exhausted() const
    {
        return exhausted_;
    }
    // Stopped before the counter ran dry (pause or halt).
    bool
    Stopped() const
    {
        return done_ && !exhausted_;
    }

  private:
    void
    GetXY(uint32_t pos, int &x, int &y) const
    {
        if (ps_)
            {
                ps_->GetPixel(pos, sh_.full, &x, &y);
                return;
            }
        const uint32_t w = uint32_t(sh_.full.x1 - sh_.full.x0);
        x = sh_.full.x0 + int(pos % w);
        y = sh_.full.y0 + int(pos / w);
    }

    PixelBlockShared &sh_;
    const PixelSampler *ps_;
    Film &film_;
    StopFn stop_;
    uint32_t pos_ = 0u, end_ = 0u;
    bool done_ = false, exhausted_ = false;
    uint64_t claimed_ = 0ull;
};

} // namespace lux2

#endif // LUX2_PIXELBLOCKSOURCE_H
