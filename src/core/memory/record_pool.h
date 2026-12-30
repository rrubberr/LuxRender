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

// Append only record pool for many writers.
//
// Each writer touches only its own segments, so places them on
// that worker's NUMA node.
// TODO: not necessary once NUMA aware?

#ifndef LUX2_CORE_MEMORY_RECORD_POOL_H
#define LUX2_CORE_MEMORY_RECORD_POOL_H

#include "core/memory/par_buffer.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace lux2
{
inline constexpr uint32_t kSegLog2 = 12;
inline constexpr uint32_t kSegRecs = 1u << kSegLog2;
inline constexpr uint32_t kNoRecord = 0xFFFFFFFFu;

class RecordPool
{
  public:
    RecordPool() = default;
    RecordPool(const RecordPool &) = delete;
    RecordPool &operator=(const RecordPool &) = delete;

    // Reserve room for `maxRecords` records of `words` 32-bit words each,
    // plus `slackSegs` segments . `sideWords` > 0 adds a parallel array
    // of that many words per record for metadata.
    void
    Init(uint32_t words, uint64_t maxRecords, uint32_t slackSegs,
         uint32_t sideWords = 0)
    {
        words_ = words;
        sideWords_ = sideWords;
        const uint64_t segs
            = (maxRecords + kSegRecs - 1) / kSegRecs + slackSegs + 1;
        // Ids are 32 bit.
        capSegs_
            = uint32_t(std::min<uint64_t>(segs, 0xFFFFFFFFull >> kSegLog2));
        mem_.Reserve(std::size_t(capSegs_) * kSegRecs * words
                     * sizeof(uint32_t));
        if (sideWords)
            side_.Reserve(std::size_t(capSegs_) * kSegRecs * sideWords
                          * sizeof(uint32_t));
        if (!fill_ || fillCap_ < capSegs_)
            {
                fill_.reset(new uint32_t[capSegs_]);
                fillCap_ = capSegs_;
            }
        Reset();
    }

    void
    Reset()
    {
        next_.store(0, std::memory_order_relaxed);
        overflow_.store(false, std::memory_order_relaxed);
    }

    uint32_t
    Words() const
    {
        return words_;
    }
    uint32_t *
    Base()
    {
        return static_cast<uint32_t *>(mem_.data());
    }
    const uint32_t *
    Base() const
    {
        return static_cast<const uint32_t *>(mem_.data());
    }
    uint32_t
    SideWords() const
    {
        return sideWords_;
    }
    uint32_t *
    SideBase()
    {
        return static_cast<uint32_t *>(side_.data());
    }
    const uint32_t *
    SideBase() const
    {
        return static_cast<const uint32_t *>(side_.data());
    }

    // Segments handed out so far. Valid after the writers have joined.
    uint32_t
    SegCount() const
    {
        return std::min(next_.load(std::memory_order_relaxed), capSegs_);
    }
    uint32_t
    SegFill(uint32_t s) const
    {
        return fill_[s];
    }
    bool
    Overflowed() const
    {
        return overflow_.load(std::memory_order_relaxed);
    }

    // Sum of fills. O(segments), call once after the writers join.
    uint64_t
    TotalRecords() const
    {
        uint64_t t = 0;
        const uint32_t n = SegCount();
        for (uint32_t s = 0; s < n; ++s)
            t += fill_[s];
        return t;
    }

    const uint32_t *
    Record(uint32_t id) const
    {
        return Base() + std::size_t(id) * words_;
    }

    // Writer side, returns a segment index, or kNoRecord on exhaustion.
    uint32_t
    AcquireSegment()
    {
        const uint32_t s = next_.fetch_add(1, std::memory_order_relaxed);
        if (s >= capSegs_)
            {
                overflow_.store(true, std::memory_order_relaxed);
                return kNoRecord;
            }
        return s;
    }
    void
    CloseSegment(uint32_t s, uint32_t fill)
    {
        fill_[s] = fill;
    }

  private:
    VirtualReserve mem_, side_;
    std::unique_ptr<uint32_t[]> fill_;
    uint32_t fillCap_ = 0;
    uint32_t capSegs_ = 0;
    uint32_t words_ = 0;
    uint32_t sideWords_ = 0;
    std::atomic<uint32_t> next_{ 0 };
    std::atomic<bool> overflow_{ false };
};

// A worker's private append cursor into a RecordPool.
class RecordLog
{
  public:
    static constexpr uint32_t kPacket = 32; // >= any SimdLanes

    void
    Bind(RecordPool *p)
    {
        pool_ = p;
        seg_ = kNoRecord;
        count_ = 0;
    }

    // First global id of k consecutive records, or kNoRecord if the pool
    // is exhausted.
    uint32_t
    Reserve(uint32_t k)
    {
        if (seg_ == kNoRecord || count_ + kPacket > kSegRecs)
            {
                if (seg_ != kNoRecord)
                    pool_->CloseSegment(seg_, count_);
                seg_ = pool_->AcquireSegment();
                count_ = 0;
                if (seg_ == kNoRecord)
                    return kNoRecord;
            }
        const uint32_t id = (seg_ << kSegLog2) + count_;
        count_ += k;
        return id;
    }

    // Publish the open segment's fill. Call once when the worker is done.
    void
    Close()
    {
        if (seg_ != kNoRecord)
            pool_->CloseSegment(seg_, count_);
        seg_ = kNoRecord;
        count_ = 0;
    }

  private:
    RecordPool *pool_ = nullptr;
    uint32_t seg_ = kNoRecord;
    uint32_t count_ = 0;
};

} // namespace lux2

#endif // LUX2_CORE_MEMORY_RECORD_POOL_H
