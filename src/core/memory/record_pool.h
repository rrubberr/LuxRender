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
        void Init(uint32_t words, uint64_t maxRecords, uint32_t slackSegs,
                  uint32_t sideWords = 0)
        {
            m_words = words;
            m_sideWords = sideWords;
            const uint64_t segs =
                (maxRecords + kSegRecs - 1) / kSegRecs + slackSegs + 1;
            // Ids are 32 bit.
            m_capSegs = uint32_t(std::min<uint64_t>(segs, 0xFFFFFFFFull >> kSegLog2));
            m_mem.Reserve(std::size_t(m_capSegs) * kSegRecs * words *
                          sizeof(uint32_t));
            if (sideWords)
                m_side.Reserve(std::size_t(m_capSegs) * kSegRecs * sideWords *
                               sizeof(uint32_t));
            if (!m_fill || m_fillCap < m_capSegs)
            {
                m_fill.reset(new uint32_t[m_capSegs]);
                m_fillCap = m_capSegs;
            }
            Reset();
        }

        void Reset()
        {
            m_next.store(0, std::memory_order_relaxed);
            m_overflow.store(false, std::memory_order_relaxed);
        }

        uint32_t Words() const { return m_words; }
        uint32_t *Base() { return static_cast<uint32_t *>(m_mem.data()); }
        const uint32_t *Base() const
        {
            return static_cast<const uint32_t *>(m_mem.data());
        }
        uint32_t SideWords() const { return m_sideWords; }
        uint32_t *SideBase() { return static_cast<uint32_t *>(m_side.data()); }
        const uint32_t *SideBase() const
        {
            return static_cast<const uint32_t *>(m_side.data());
        }

        // Segments handed out so far. Valid after the writers have joined.
        uint32_t SegCount() const
        {
            return std::min(m_next.load(std::memory_order_relaxed), m_capSegs);
        }
        uint32_t SegFill(uint32_t s) const { return m_fill[s]; }
        bool Overflowed() const
        {
            return m_overflow.load(std::memory_order_relaxed);
        }

        // Sum of fills. O(segments), call once after the writers join.
        uint64_t TotalRecords() const
        {
            uint64_t t = 0;
            const uint32_t n = SegCount();
            for (uint32_t s = 0; s < n; ++s)
                t += m_fill[s];
            return t;
        }

        const uint32_t *Record(uint32_t id) const
        {
            return Base() + std::size_t(id) * m_words;
        }

        // Writer side, returns a segment index, or kNoRecord on exhaustion.
        uint32_t AcquireSegment()
        {
            const uint32_t s = m_next.fetch_add(1, std::memory_order_relaxed);
            if (s >= m_capSegs)
            {
                m_overflow.store(true, std::memory_order_relaxed);
                return kNoRecord;
            }
            return s;
        }
        void CloseSegment(uint32_t s, uint32_t fill) { m_fill[s] = fill; }

    private:
        VirtualReserve m_mem, m_side;
        std::unique_ptr<uint32_t[]> m_fill;
        uint32_t m_fillCap = 0;
        uint32_t m_capSegs = 0;
        uint32_t m_words = 0;
        uint32_t m_sideWords = 0;
        std::atomic<uint32_t> m_next{0};
        std::atomic<bool> m_overflow{false};
    };

    // A worker's private append cursor into a RecordPool.
    class RecordLog
    {
    public:
        static constexpr uint32_t kPacket = 32; // >= any SimdLanes

        void Bind(RecordPool *p)
        {
            m_pool = p;
            m_seg = kNoRecord;
            m_n = 0;
        }

        // First global id of k consecutive records, or kNoRecord if the pool
        // is exhausted.
        uint32_t Reserve(uint32_t k)
        {
            if (m_seg == kNoRecord || m_n + kPacket > kSegRecs)
            {
                if (m_seg != kNoRecord)
                    m_pool->CloseSegment(m_seg, m_n);
                m_seg = m_pool->AcquireSegment();
                m_n = 0;
                if (m_seg == kNoRecord)
                    return kNoRecord;
            }
            const uint32_t id = (m_seg << kSegLog2) + m_n;
            m_n += k;
            return id;
        }

        // Publish the open segment's fill. Call once when the worker is done.
        void Close()
        {
            if (m_seg != kNoRecord)
                m_pool->CloseSegment(m_seg, m_n);
            m_seg = kNoRecord;
            m_n = 0;
        }

    private:
        RecordPool *m_pool = nullptr;
        uint32_t m_seg = kNoRecord;
        uint32_t m_n = 0;
    };

} // namespace lux2

#endif // LUX2_CORE_MEMORY_RECORD_POOL_H
