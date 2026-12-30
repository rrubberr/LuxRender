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
    int
    nx() const
    {
        return (w + tile - 1) / tile;
    }
    int
    ny() const
    {
        return (h + tile - 1) / tile;
    }
    uint64_t
    Count() const
    {
        return uint64_t(nx()) * uint64_t(ny());
    }
    // Tile t in film coordinates clamped to the crop extent.
    void
    Get(uint64_t t, int *x0, int *y0, int *x1, int *y1) const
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
template <class PS> class TileJobCursorT
{
  public:
    TileJobCursorT(const TileGrid &g, ClaimCounter &ctr, const PS *ps)
        : grid_(g), ctr_(ctr), ps_(ps), nTiles_(g.Count())
    {
    }

    bool
    Next(Job &j)
    {
        for (;;)
            {
                if (pos_ < total_)
                    {
                        int x, y;
                        if (ps_)
                            ps_->GetPixel(pos_, tile_, &x, &y);
                        else
                            {
                                const uint32_t tw
                                    = uint32_t(tile_.x1 - tile_.x0);
                                x = tile_.x0 + int(pos_ % tw);
                                y = tile_.y0 + int(pos_ / tw);
                            }
                        j = Job{ x, y, 0u };
                        ++pos_;
                        return true;
                    }
                if (done_)
                    return false;
                const uint64_t t = ctr_.Claim(1);
                if (t >= nTiles_)
                    {
                        done_ = true;
                        return false;
                    }
                grid_.Get(t, &tile_.x0, &tile_.y0, &tile_.x1, &tile_.y1);
                pos_ = 0;
                total_ = ps_ ? uint32_t(ps_->TotalPixels(tile_))
                             : uint32_t(tile_.x1 - tile_.x0)
                                   * uint32_t(tile_.y1 - tile_.y0);
            }
    }

  private:
    TileGrid grid_;
    ClaimCounter &ctr_;
    const PS *ps_;
    uint64_t nTiles_;
    Tile tile_{};
    uint32_t pos_ = 0, total_ = 0;
    bool done_ = false;
};

// Photon indices [begin, end) handed out `claim` at a time.
class BlockCursor
{
  public:
    BlockCursor(uint32_t begin, uint32_t end, uint32_t claim, ClaimCounter &ctr)
        : begin_(begin), end_(end), claim_(claim), ctr_(ctr)
    {
    }
    // False once the global range is dry.
    bool
    Next(uint32_t *idx)
    {
        if (cur_ == curEnd_)
            {
                if (done_)
                    return false;
                const uint64_t off = ctr_.Claim(claim_);
                if (begin_ + off >= end_)
                    {
                        done_ = true;
                        return false;
                    }
                cur_ = uint32_t(begin_ + off);
                curEnd_ = uint32_t(
                    std::min<uint64_t>(end_, uint64_t(cur_) + claim_));
            }
        *idx = cur_++;
        return true;
    }
    bool
    Done() const
    {
        return done_ && cur_ == curEnd_;
    }

  private:
    uint32_t begin_, end_, claim_;
    ClaimCounter &ctr_;
    uint32_t cur_ = 0, curEnd_ = 0;
    bool done_ = false;
};

} // namespace sppm
} // namespace lux2

#endif // LUX2_INTEGRATORS_SPPM_JOBS_H
